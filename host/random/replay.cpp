#include "host/random/replay.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "host/checks/limits.hpp"
#include "host/checks/spec.hpp"
#include "host/random/driver.hpp"
#include "host/random/operation.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"

namespace nic::random {
namespace {

/// The largest frame of the test bench. A command has no upper limit there, so this
/// one is of the file.
constexpr std::uint64_t kMostBytes = checks::kLargestFrame;
/// Zeros are not written, so a small file could ask for a lot of memory.
constexpr std::uint64_t kMostBytesOfAll = std::uint64_t{1} << 28U;
constexpr std::uint64_t kLongestRunNs = 1'000'000'000;
constexpr std::uint64_t kLastAccess = 1'000'000;

constexpr std::array<std::string_view, 4> kEndings = {"pass", "fail", "error", "crash"};

// ---------------------------------------------------------------------------------------
// Writing

/// A flat JSON object. The order of the fields is fixed, so that equal runs give equal
/// bytes.
class Line {
  public:
    Line& number(std::string_view key, std::uint64_t value) {
        return raw(key, std::to_string(value));
    }
    Line& text(std::string_view key, std::string_view value) {
        std::string quoted = "\"";
        for (const char letter : value) {
            // No text of this program has one of these, and so the reader needs no escapes.
            const bool plain = letter >= ' ' && letter <= '~' && letter != '"' && letter != '\\';
            quoted += plain ? letter : '?';
        }
        return raw(key, quoted + "\"");
    }
    /// Zeros at the end are left out, and `size` counts them.
    Line& bytes(const ByteString& value) {
        const auto last = std::ranges::find_if(value.rbegin(), value.rend(),
                                               [](std::uint8_t byte) { return byte != 0; });
        std::string digits;
        digits.reserve(2 * value.size());
        for (auto byte = value.begin(); byte != last.base(); ++byte) {
            constexpr std::string_view kDigits = "0123456789abcdef";
            digits += kDigits[*byte >> 4U];
            digits += kDigits[*byte & 0xFU];
        }
        return number("size", value.size()).text("bytes", digits);
    }
    [[nodiscard]] std::string str() const { return "{" + fields_ + "}\n"; }

  private:
    Line& raw(std::string_view key, std::string_view value) {
        fields_ += std::format("{}\"{}\":{}", fields_.empty() ? "" : ",", key, value);
        return *this;
    }
    std::string fields_;
};

std::string hex64(std::uint64_t value) { return std::format("{:016x}", value); }

/// Shows damage of a file. It is no protection against a person.
std::uint64_t checksum(std::string_view text) {
    std::uint64_t sum = 0xCBF29CE484222325;
    for (const char letter : text) {
        sum = (sum ^ static_cast<std::uint8_t>(letter)) * 0x100000001B3;
    }
    return sum;
}

void put_action(Line& line, const Action& action) {
    struct Visitor {
        Line* line;
        void operator()(const SendCommand& command) const {
            line->text("op", "command").bytes(command.bytes);
        }
        void operator()(const SendFrame& frame) const {
            line->text("op", "frame")
                .number("delay_ns", frame.delay_ns)
                .number("classify_ns", frame.classify_ns)
                .bytes(frame.bytes);
        }
        void operator()(const SetLink& link) const {
            line->text("op", "link")
                .number("up", link.up ? 1 : 0)
                .number("rate_kbit", link.rate_kbit);
        }
        void operator()(const ReadConfig& /*read*/) const { line->text("op", "config"); }
        void operator()(const RaiseEvent& raise) const {
            line->text("op", "raise").number("event", raise.event);
        }
        void operator()(const RaiseQueue& raise) const {
            line->text("op", "raise_queue").number("queue", raise.queue);
        }
        void operator()(const LoseNext& loss) const {
            line->text("op", "lose").number("event", loss.event);
        }
        void operator()(const HoldGeneration& hold) const {
            line->text("op", "hold").number("on", hold.on ? 1 : 0);
        }
        void operator()(const Wait& /*wait*/) const { line->text("op", "wait"); }
        void operator()(const OfferChains& chains) const {
            std::string pieces;
            for (const Piece& piece : chains.pieces) {
                pieces += std::format("{}{}{}", pieces.empty() ? "" : " ",
                                      piece.writable ? 'w' : 'r', piece.size);
            }
            line->text("op", "offer")
                .number("queue", chains.queue)
                .number("copies", chains.copies)
                .number("cause", chains.cause)
                .number("variant", chains.variant)
                .number("kick", chains.kick ? 1 : 0)
                .text("pieces", pieces)
                .bytes(chains.bytes);
        }
        void operator()(const RingDoorbell& doorbell) const {
            line->text("op", "doorbell").number("queue", doorbell.queue);
        }
        void operator()(const SetQuiet& quiet) const {
            line->text("op", "quiet").number("queue", quiet.queue).number("on", quiet.on ? 1 : 0);
        }
        void operator()(const SetEnable& enable) const {
            line->text("op", "enable")
                .number("queue", enable.queue)
                .number("on", enable.on ? 1 : 0)
                .number("repair", enable.repair ? 1 : 0);
        }
        void operator()(const RequestReset& /*reset*/) const { line->text("op", "reset"); }
        void operator()(const BringUp& start) const {
            line->text("op", "start")
                .text("negotiated", hex64(start.features))
                .number("left_off", start.left_off);
        }
        void operator()(const Stick& stick) const { put_dma("stick", stick.chain, stick.step); }
        void operator()(const FinishDma& finish) const {
            put_dma("finish", finish.chain, finish.step);
        }
        void operator()(const ExpireCoalescing& expire) const {
            line->text("op", "expire").number("queue", expire.queue);
        }
        void put_dma(std::string_view name, std::uint64_t chain, DmaStep step) const {
            line->text("op", name).number("chain", chain).number("step", std::to_underlying(step));
        }
    };
    std::visit(Visitor{&line}, action);
}

// ---------------------------------------------------------------------------------------
// Reading

/// The first problem ends the reading, from any depth.
struct Problem {
    std::string what;
};
template <typename Value>
using Read = std::expected<Value, Problem>;

std::unexpected<Problem> problem(std::string what) {
    return std::unexpected{Problem{std::move(what)}};
}

/// Of the first one that is a problem. At least one is.
template <typename... Values>
std::unexpected<Problem> first_problem(const Read<Values>&... reads) {
    Problem first;
    const auto take = [&](const auto& read) {
        if (!read) {
            first = read.error();
        }
        return read.has_value();
    };
    (void)(take(reads) && ...);
    return std::unexpected{first};
}

template <typename Number>
std::optional<Number> to_number(std::string_view text, int base) {
    Number value{};
    const auto [end, error] = std::from_chars(text.begin(), text.end(), value, base);
    const bool whole = error == std::errc{} && end == text.end();
    return whole ? std::optional{value} : std::nullopt;
}

/// The fields of a line in their order. Only what Line writes is understood.
class Fields {
  public:
    [[nodiscard]] static Read<Fields> of(std::string_view line) {
        Fields fields;
        if (!line.starts_with('{') || !line.ends_with('}') || line.size() < 2) {
            return problem("no JSON object");
        }
        line = line.substr(1, line.size() - 2);
        while (!line.empty()) {
            constexpr std::string_view kBehindKey = "\":";
            const std::size_t end = line.find(kBehindKey, 1);
            if (line.front() != '"' || end == std::string_view::npos) {
                return problem("no field");
            }
            const std::string_view key = line.substr(1, end - 1);
            line.remove_prefix(end + kBehindKey.size());
            const bool quoted = line.starts_with('"');
            const std::size_t size = line.find(quoted ? '"' : ',', quoted ? 1 : 0);
            if (quoted && size == std::string_view::npos) {
                return problem(std::format("{}: no end of the text", key));
            }
            fields.items_.emplace_back(key, line.substr(quoted ? 1 : 0, size - (quoted ? 1 : 0)));
            line.remove_prefix(std::min(line.size(), quoted ? size + 1 : size));
            if (!line.empty() && (line.front() != ',' || line.size() == 1)) {
                return problem(std::format("{}: no comma behind it", key));
            }
            line.remove_prefix(line.empty() ? 0 : 1);
        }
        return fields;
    }

    [[nodiscard]] bool has(std::string_view key) const { return find(key).has_value(); }
    [[nodiscard]] Read<std::string> text(std::string_view key) const {
        const auto found = find(key);
        return found ? Read<std::string>{std::string{*found}} : missing(key);
    }
    [[nodiscard]] Read<std::uint64_t> number(std::string_view key, std::uint64_t smallest,
                                             std::uint64_t largest) const {
        const auto found = find(key);
        if (!found) {
            return missing(key);
        }
        const auto value = to_number<std::uint64_t>(*found, 10);
        if (!value) {
            return problem(std::format("{}: no number", key));
        }
        if (*value < smallest || *value > largest) {
            return problem(
                std::format("{}: {} is not in {} to {}", key, *value, smallest, largest));
        }
        return *value;
    }
    [[nodiscard]] Read<std::uint64_t> hexadecimal(std::string_view key) const {
        const auto found = find(key);
        if (!found) {
            return missing(key);
        }
        const auto value = to_number<std::uint64_t>(*found, 16);
        return value ? Read<std::uint64_t>{*value}
                     : problem(std::format("{}: no hexadecimal number", key));
    }
    [[nodiscard]] Read<ByteString> bytes(std::uint64_t smallest) const {
        const auto size = number("size", smallest, kMostBytes);
        const auto digits = text("bytes");
        if (!size || !digits) {
            return first_problem(size, digits);
        }
        if (digits->size() % 2 != 0 || digits->size() / 2 > *size) {
            return problem(
                std::format("bytes: {} digits do not fit size {}", digits->size(), *size));
        }
        ByteString bytes;
        bytes.reserve(*size);
        for (std::size_t i = 0; i < digits->size(); i += 2) {
            const auto byte = to_number<std::uint8_t>(std::string_view{*digits}.substr(i, 2), 16);
            if (!byte) {
                return problem("bytes: no hexadecimal digits");
            }
            bytes.push_back(*byte);
        }
        bytes.resize(*size);
        return bytes;
    }

  private:
    [[nodiscard]] std::optional<std::string_view> find(std::string_view key) const {
        const auto item =
            std::ranges::find(items_, key, &std::pair<std::string_view, std::string_view>::first);
        return item == items_.end() ? std::nullopt : std::optional{item->second};
    }
    static std::unexpected<Problem> missing(std::string_view key) {
        return problem(std::format("{} is missing", key));
    }

    std::vector<std::pair<std::string_view, std::string_view>> items_;
};

/// One number that becomes one operation.
template <typename Make>
Read<Action> with_number(const Fields& fields, std::string_view key, std::uint64_t largest,
                         Make make) {
    return fields.number(key, 0, largest).transform([&](std::uint64_t value) {
        return Action{make(static_cast<std::uint32_t>(value))};
    });
}

Read<Action> read_frame(const Fields& fields, Profile profile) {
    const auto delay = fields.number("delay_ns", 0, kLongestRunNs);
    const auto classify = fields.number("classify_ns", 0, checks::longest_dma_ns(profile));
    auto bytes = fields.bytes(0);
    if (!delay || !classify || !bytes) {
        return first_problem(delay, classify, bytes);
    }
    return SendFrame{.bytes = std::move(*bytes), .delay_ns = *delay, .classify_ns = *classify};
}

Read<Action> read_link(const Fields& fields) {
    const auto up = fields.number("up", 0, 1);
    if (!up) {
        return std::unexpected{up.error()};
    }
    return with_number(
               fields, "rate_kbit", 0xFFFFFFFF,
               [&](std::uint32_t rate) { return SetLink{.up = *up == 1, .rate_kbit = rate}; })
        .and_then([](Action action) -> Read<Action> {
            const auto& link = std::get<SetLink>(action);
            if (link.up && link.rate_kbit < checks::kLowestRateKbit) {
                return problem("rate_kbit: a link needs 1000000 or more");
            }
            return action;
        });
}

Read<Action> read_event(const Fields& fields, bool lost, Scope scope) {
    return with_number(fields, "event", EVENT_COUNT - 1,
                       [](std::uint32_t event) { return RaiseEvent{.event = event}; })
        .and_then([&](const Action& action) -> Read<Action> {
            const std::uint32_t event = std::get<RaiseEvent>(action).event;
            const bool of_a_queue = event == EVENT_QUEUE && (!lost || scope < Scope::queues);
            if (of_a_queue || (lost && event == EVENT_TIMER)) {
                return problem(std::format("event: {} is not possible here", event));
            }
            return lost ? Action{LoseNext{.event = event}} : action;
        });
}

/// `r12 r60 w1`: the descriptors of a chain, readable or writable, and their sizes.
Read<std::vector<Piece>> read_pieces(std::string_view text) {
    std::vector<Piece> pieces;
    for (const auto part : std::views::split(text, ' ')) {
        const std::string_view word{part};
        const auto size = to_number<std::uint32_t>(word.substr(word.empty() ? 0 : 1), 10);
        if (!size || (word.front() != 'r' && word.front() != 'w')) {
            return problem(std::format("pieces: '{}' is no descriptor", word));
        }
        pieces.push_back({.size = *size, .writable = word.front() == 'w'});
    }
    return pieces;
}

Read<Action> read_offer(const Fields& fields, Profile profile) {
    const checks::spec::Numbers numbers = checks::spec::numbers(profile);
    const auto queue = fields.number("queue", 0, numbers.queues() - 1);
    const auto copies = fields.number("copies", 1, kMostEntries);
    const auto cause = fields.number("cause", 0, kLastCause);
    const auto variant = fields.number("variant", 0, 0xFFFFFFFF);
    const auto kick = fields.number("kick", 0, 1);
    const auto pieces = fields.text("pieces").and_then(read_pieces);
    auto bytes = fields.bytes(0);
    if (!queue || !copies || !cause || !variant || !kick || !pieces || !bytes) {
        return first_problem(queue, copies, cause, variant, kick, pieces, bytes);
    }
    OfferChains chains{.queue = static_cast<std::uint32_t>(*queue),
                       .copies = static_cast<std::uint32_t>(*copies),
                       .cause = static_cast<std::uint32_t>(*cause),
                       .variant = static_cast<std::uint32_t>(*variant),
                       .kick = *kick == 1,
                       .pieces = *pieces,
                       .bytes = std::move(*bytes)};
    if (!is_legal(chains, numbers)) {
        return problem("pieces: no legal chain for this queue");
    }
    return chains;
}

Read<Action> read_enable(const Fields& fields, Profile profile) {
    const auto queue = fields.number("queue", 0, checks::spec::numbers(profile).queues() - 1);
    const auto on = fields.number("on", 0, 1);
    const auto repair = fields.number("repair", 0, 1);
    if (!queue || !on || !repair) {
        return first_problem(queue, on, repair);
    }
    return SetEnable{
        .queue = static_cast<std::uint32_t>(*queue), .on = *on == 1, .repair = *repair == 1};
}

Read<Action> read_quiet(const Fields& fields, Profile profile) {
    const auto queue = fields.number("queue", 0, checks::spec::numbers(profile).queues() - 1);
    const auto on = fields.number("on", 0, 1);
    if (!queue || !on) {
        return first_problem(queue, on);
    }
    return SetQuiet{.queue = static_cast<std::uint32_t>(*queue), .on = *on == 1};
}

Read<Action> read_start(const Fields& fields, Profile profile) {
    const auto features = fields.hexadecimal("negotiated");
    const auto left_off = fields.number("left_off", 0, checks::spec::numbers(profile).queue_mask());
    if (!features || !left_off) {
        return first_problem(features, left_off);
    }
    if (!checks::may_negotiate(*features)) {
        return problem("negotiated: a driver cannot negotiate these features");
    }
    return BringUp{.features = *features, .left_off = static_cast<std::uint32_t>(*left_off)};
}

template <typename Dma>
Read<Action> read_dma(const Fields& fields) {
    const auto chain = fields.number("chain", 0, ~std::uint64_t{0});
    const auto step = fields.number("step", 0, std::to_underlying(DmaStep::index));
    if (!chain || !step) {
        return first_problem(chain, step);
    }
    return Dma{.chain = *chain, .step = static_cast<DmaStep>(*step)};
}

/// The operations that only a card with queues has.
Read<Action> read_queue_action(const Fields& fields, std::string_view kind, Profile profile) {
    if (kind == "offer") {
        return read_offer(fields, profile);
    }
    if (kind == "doorbell") {
        return with_number(fields, "queue", checks::spec::numbers(profile).queues() - 1,
                           [](std::uint32_t queue) { return RingDoorbell{.queue = queue}; });
    }
    if (kind == "quiet") {
        return read_quiet(fields, profile);
    }
    if (kind == "enable") {
        return read_enable(fields, profile);
    }
    if (kind == "reset") {
        return RequestReset{};
    }
    if (kind == "start") {
        return read_start(fields, profile);
    }
    if (kind == "stick") {
        return read_dma<Stick>(fields);
    }
    if (kind == "finish") {
        return read_dma<FinishDma>(fields);
    }
    if (kind == "expire") {
        return with_number(fields, "queue", checks::spec::numbers(profile).queues() - 1,
                           [](std::uint32_t queue) { return ExpireCoalescing{.queue = queue}; });
    }
    return problem(std::format("op: {} is unknown", kind));
}

Read<Action> read_action(const Fields& fields, Profile profile, Scope scope) {
    const auto kind = fields.text("op");
    if (!kind) {
        return std::unexpected{kind.error()};
    }
    if (*kind == "command") {
        return fields.bytes(checks::kCommandBytes.smallest).transform([](ByteString bytes) {
            return Action{SendCommand{.bytes = std::move(bytes)}};
        });
    }
    if (*kind == "frame") {
        return read_frame(fields, profile);
    }
    if (*kind == "link") {
        return read_link(fields);
    }
    if (*kind == "config") {
        return ReadConfig{};
    }
    if (*kind == "raise" || *kind == "lose") {
        return read_event(fields, *kind == "lose", scope);
    }
    if (*kind == "raise_queue") {
        return with_number(fields, "queue", checks::spec::numbers(profile).queues() - 1,
                           [](std::uint32_t queue) { return RaiseQueue{.queue = queue}; });
    }
    if (*kind == "hold") {
        return with_number(fields, "on", 1,
                           [](std::uint32_t on) { return HoldGeneration{.on = on == 1}; });
    }
    if (*kind == "wait") {
        return Wait{};
    }
    return read_queue_action(fields, *kind, profile);
}

Read<Operation> read_operation(const Fields& fields, Profile profile, Scope scope) {
    const auto id = fields.number("id", 0, ~std::uint64_t{0});
    const auto run = fields.number("run_ns", 0, kLongestRunNs);
    auto action = read_action(fields, profile, scope);
    if (!id || !run || !action) {
        return first_problem(id, run, action);
    }
    if (!fits(*action, scope)) {
        return problem(
            std::format("op: a file of version {} has no such operation", version_of(scope)));
    }
    Operation operation{.id = *id, .action = std::move(*action), .place = {}, .run_ns = *run};
    for (const bool after : {false, true}) {
        const std::string_view key = after ? "after_access" : "before_access";
        if (!fields.has(key)) {
            continue;
        }
        const auto access = fields.number(key, 1, kLastAccess);
        if (!access) {
            return std::unexpected{access.error()};
        }
        operation.place = {.access = static_cast<std::uint32_t>(*access), .after = after};
    }
    const auto* hold = std::get_if<HoldGeneration>(&operation.action);
    if (operation.place && hold != nullptr && hold->on) {
        return problem("an old generation is switched on between passes only");
    }
    return operation;
}

Read<RingPlan> read_rings(const Fields& fields, Profile profile) {
    const auto entries = fields.number("ring_entries", kFewestEntries, most_entries(profile));
    const auto base = fields.number("ring_base", 0, 0xFFFF);
    const auto latencies = fields.number("latencies", 0, 0xFFFFFFFF);
    if (!entries || !base || !latencies) {
        return first_problem(entries, base, latencies);
    }
    if (!std::has_single_bit(*entries)) {
        return problem("ring_entries: no power of two");
    }
    return RingPlan{.entries = static_cast<std::uint32_t>(*entries),
                    .base = static_cast<std::uint32_t>(*base),
                    .latencies = static_cast<std::uint32_t>(*latencies)};
}

Read<Beginning> read_beginning(const Fields& fields, Profile profile, Scope scope) {
    const auto features = fields.hexadecimal("features");
    const auto time = fields.number("time_us", 0, 0xFFFFFFFF);
    const auto generation = fields.number("tbl_gen", 0, 0xFFFFFFFF);
    const auto number = fields.number("cc_seq", 0, 0xFFFFFFFF);
    if (!features || !time || !generation || !number) {
        return first_problem(features, time, generation, number);
    }
    if (!checks::may_negotiate(*features)) {
        return problem("features: a driver cannot negotiate them");
    }
    Beginning beginning{.features = *features,
                        .time_us = static_cast<std::uint32_t>(*time),
                        .tbl_gen = static_cast<std::uint32_t>(*generation),
                        .cc_seq = static_cast<std::uint32_t>(*number)};
    if (scope >= Scope::queues) {
        const auto rings = read_rings(fields, profile);
        if (!rings) {
            return std::unexpected{rings.error()};
        }
        beginning.rings = *rings;
    }
    return beginning;
}

/// Reads line by line. Each line has to be the one that this program writes for what was
/// read, so an unknown, repeated or moved field is a problem as well.
class Reader {
  public:
    explicit Reader(std::string_view text) : text_{text} {}

    std::expected<Replay, std::string> read() {
        while (place_ < text_.size() && !ended_) {
            const std::size_t end = text_.find('\n', place_);
            if (end == std::string_view::npos) {
                return error("the file is cut inside this line");
            }
            const std::string_view line = text_.substr(place_, end - place_);
            ++number_;
            const auto fields = Fields::of(line);
            const auto written = fields ? take(*fields) : std::unexpected{fields.error()};
            if (!written) {
                return error(written.error().what);
            }
            if (std::string_view{*written} != text_.substr(place_, line.size() + 1)) {
                return error("a field is unknown, repeated, or not at its place");
            }
            place_ = end + 1;
        }
        if (!ended_) {
            return error("the file is cut, it has no ending");
        }
        if (place_ != text_.size()) {
            return error("something follows the ending");
        }
        return std::move(replay_);
    }

  private:
    [[nodiscard]] std::unexpected<std::string> error(std::string_view what) const {
        return std::unexpected{std::format("line {}: {}", number_, what)};
    }

    /// Returns the line as it should be.
    Read<std::string> take(const Fields& fields) {
        if (number_ == 1) {
            return take_header(fields);
        }
        if (fields.has("features")) {
            return take_beginning(fields);
        }
        if (fields.has("id")) {
            return take_operation(fields);
        }
        if (fields.has("steps")) {
            return take_episode_end(fields);
        }
        if (fields.has("end")) {
            return take_ending(fields);
        }
        return problem("no line of a replay file");
    }

    Read<std::string> take_header(const Fields& fields) {
        const auto version = fields.number("replay", 0, ~std::uint64_t{0});
        if (!version) {
            return problem("no replay file: " + version.error().what);
        }
        if (*version < kReplayVersion || *version > kCoalescingVersion) {
            return problem(std::format("version {} is unknown, this program reads {} to {}",
                                       *version, kReplayVersion, kCoalescingVersion));
        }
        const auto commit = fields.text("commit");
        const auto build = fields.text("build");
        const auto profile = fields.text("profile");
        const auto seed = fields.number("seed", 0, ~std::uint64_t{0});
        if (!commit || !build || !profile || !seed) {
            return problem("commit, build, profile or seed is missing or wrong");
        }
        if (*profile != name(Profile::primary) && *profile != name(Profile::small)) {
            return problem(std::format("profile: {} is unknown", *profile));
        }
        replay_.identity = {.commit = *commit, .build = *build};
        replay_.profile = *profile == name(Profile::small) ? Profile::small : Profile::primary;
        replay_.seed = *seed;
        replay_.scope = static_cast<Scope>(*version - kReplayVersion);
        return header_line(replay_.identity, replay_.profile, replay_.seed, replay_.scope);
    }

    Read<std::string> take_beginning(const Fields& fields) {
        if (open_) {
            return problem("an episode begins before the end of the last one");
        }
        const auto beginning = read_beginning(fields, replay_.profile, replay_.scope);
        if (!beginning) {
            return std::unexpected{beginning.error()};
        }
        open_ = true;
        replay_.episodes.push_back({.episode = {.beginning = *beginning, .operations = {}}});
        return episode_line(*beginning);
    }

    Read<std::string> take_operation(const Fields& fields) {
        if (!open_) {
            return problem("an operation outside of an episode");
        }
        auto operation = read_operation(fields, replay_.profile, replay_.scope);
        if (!operation) {
            return std::unexpected{operation.error()};
        }
        if (const auto* command = std::get_if<SendCommand>(&operation->action)) {
            bytes_ += command->bytes.size();
        } else if (const auto* frame = std::get_if<SendFrame>(&operation->action)) {
            bytes_ += frame->bytes.size();
        } else if (const auto* chains = std::get_if<OfferChains>(&operation->action)) {
            bytes_ += chains->bytes.size();
        }
        if (bytes_ > kMostBytesOfAll) {
            return problem("the operations hold more than 256 MiB");
        }
        auto& operations = replay_.episodes.back().episode.operations;
        operations.push_back(std::move(*operation));
        return operation_line(operations.back());
    }

    Read<std::string> take_episode_end(const Fields& fields) {
        const auto steps = fields.number("steps", 0, ~std::uint64_t{0});
        const auto hash = fields.hexadecimal("hash");
        if (!steps || !hash) {
            return first_problem(steps, hash);
        }
        if (!open_ || *steps != replay_.episodes.back().episode.operations.size()) {
            return problem("steps: not the number of operations before this line");
        }
        open_ = false;
        replay_.episodes.back().steps = *steps;
        replay_.episodes.back().hash = *hash;
        return episode_end_line(*steps, *hash);
    }

    Read<std::string> take_ending(const Fields& fields) {
        if (open_ || replay_.episodes.empty()) {
            return problem("the ending comes before the end of an episode");
        }
        const auto ending = fields.text("end");
        const auto* const found =
            std::ranges::find(kEndings, ending ? std::string_view{*ending} : std::string_view{});
        if (found == kEndings.end()) {
            return problem("end: the way of the ending is unknown");
        }
        replay_.ending = static_cast<Ending>(found - kEndings.begin());
        if (replay_.ending == Ending::fail) {
            const auto check = fields.text("check");
            const auto rule = fields.text("rule");
            const auto field = fields.text("field");
            if (!check || !rule || !field) {
                return problem("check, rule or field is missing");
            }
            replay_.failure = {.check = *check, .rule = *rule, .field = *field};
        }
        const std::string_view before = text_.substr(0, place_);
        const auto sum = fields.hexadecimal("sum");
        if (!sum || *sum != checksum(before)) {
            return problem("the checksum is wrong, so the file is damaged");
        }
        ended_ = true;
        return ending_line(before, replay_.ending, replay_.failure);
    }

    std::string_view text_;
    std::size_t place_ = 0;
    std::size_t number_ = 0;
    std::uint64_t bytes_ = 0;
    bool open_ = false;
    bool ended_ = false;
    Replay replay_;
};

}  // namespace

std::string header_line(const Identity& identity, Profile profile, std::uint64_t seed,
                        Scope scope) {
    return Line{}
        .number("replay", version_of(scope))
        .text("commit", identity.commit)
        .text("build", identity.build)
        .text("profile", name(profile))
        .number("seed", seed)
        .str();
}

std::string episode_line(const Beginning& beginning) {
    Line line;
    line.text("features", hex64(beginning.features))
        .number("time_us", beginning.time_us)
        .number("tbl_gen", beginning.tbl_gen)
        .number("cc_seq", beginning.cc_seq);
    if (beginning.rings) {
        line.number("ring_entries", beginning.rings->entries)
            .number("ring_base", beginning.rings->base)
            .number("latencies", beginning.rings->latencies);
    }
    return line.str();
}

std::string operation_line(const Operation& operation) {
    Line line;
    line.number("id", operation.id).number("run_ns", operation.run_ns);
    if (operation.place) {
        line.number(operation.place->after ? "after_access" : "before_access",
                    operation.place->access);
    }
    put_action(line, operation.action);
    return line.str();
}

std::string episode_end_line(std::uint64_t steps, std::uint64_t hash) {
    return Line{}.number("steps", steps).text("hash", hex64(hash)).str();
}

std::string ending_line(std::string_view text, Ending ending, const Failure& failure) {
    Line line;
    line.text("end", kEndings.at(std::to_underlying(ending)));
    if (ending == Ending::fail) {
        line.text("check", failure.check).text("rule", failure.rule).text("field", failure.field);
    }
    return line.text("sum", hex64(checksum(text))).str();
}

std::string to_text(const Replay& replay) {
    std::string text = header_line(replay.identity, replay.profile, replay.seed, replay.scope);
    for (const RecordedEpisode& recorded : replay.episodes) {
        text += episode_line(recorded.episode.beginning);
        for (const Operation& operation : recorded.episode.operations) {
            text += operation_line(operation);
        }
        text += episode_end_line(recorded.steps, recorded.hash);
    }
    return text + ending_line(text, replay.ending, replay.failure);
}

std::expected<Replay, std::string> parse_replay(std::string_view text) {
    return Reader{text}.read();
}

std::optional<std::string> close_unfinished(std::string_view text, Ending ending) {
    // The last line may be half written. Its operation has not acted then.
    text = text.substr(0, text.rfind('\n') + 1);
    constexpr std::string_view kEpisode = "{\"features\":";
    const std::size_t header = text.find('\n') + 1;
    const std::size_t episode = text.rfind(kEpisode);
    if (header == 0 || episode == std::string_view::npos) {
        return std::nullopt;
    }
    const std::string_view last = text.substr(episode);
    const auto operations = static_cast<std::uint64_t>(std::ranges::count(last, '\n')) - 1;
    std::string closed{text.substr(0, header)};
    closed += last;
    closed += episode_end_line(operations, 0);
    return closed + ending_line(closed, ending, {});
}

std::optional<std::string> foreign(const Identity& file, const Identity& program) {
    const bool clean = file.commit != "unknown" && !file.commit.ends_with('+');
    if (file.build == program.build || (clean && file.commit == program.commit)) {
        return std::nullopt;
    }
    return std::format("the file is from commit {} (build {}), this program from {} (build {})",
                       file.commit, file.build, program.commit, program.build);
}

}  // namespace nic::random
