#include "host/random/generator.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "host/checks/limits.hpp"
#include "host/checks/spec.hpp"
#include "host/checks/suite.hpp"
#include "host/random/commands.hpp"
#include "host/random/frames.hpp"
#include "host/random/operation.hpp"
#include "host/random/random.hpp"
#include "host/reference/command.hpp"
#include "host/reference/settings.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"

namespace nic::random {
namespace {

constexpr std::array<std::string_view, kFamilies> kFamilyNames = {
    "PROMISC and ALLMULTI",
    "MAC_TABLE_SET",
    "MAC_ADDR_SET",
    "VLAN commands",
    "VQ_PAIRS_SET",
    "RSS_CONFIG",
    "coalescing",
    "unknown codes",
    "frames",
    "link changes",
    "configuration reads",
    "raised events",
    "lost events",
    "old generations",
    "clock steps",
    "receive buffers",
    "sent frames",
    "damaged rings",
    "queue stops",
    "resets",
    "stuck DMA",
    "early DMA",
    "quiet rings",
    "expired timers",
};

/// VERSION_1, CTRL_VQ and MQ are always there (HIF-03).
constexpr std::uint64_t kNeeded =
    (std::uint64_t{1} << 32U) | (std::uint64_t{1} << 17U) | (std::uint64_t{1} << 22U);
/// CTRL_RX, CTRL_VLAN, CTRL_MAC_ADDR, NOTF_COAL and RSS, on which commands depend.
constexpr std::array<std::uint32_t, 5> kOfCommands = {18, 19, 23, 53, 60};
/// The same, then MAC and STATUS.
constexpr std::array<std::uint32_t, 7> kOptional = {18, 19, 23, 53, 60, 5, 16};
constexpr std::uint32_t kControlVlan = 19;

constexpr std::uint64_t kAccessNs = 100;

Family family_of(reference::Kind kind) {
    using reference::Kind;
    switch (kind) {
        case Kind::promisc:
        case Kind::allmulti:
            return Family::rx_mode;
        case Kind::mac_table_set:
            return Family::mac_table;
        case Kind::mac_addr_set:
            return Family::mac_address;
        case Kind::vlan_add:
        case Kind::vlan_del:
            return Family::vlan;
        case Kind::vq_pairs_set:
            return Family::pairs;
        case Kind::rss_config:
            return Family::rss;
        case Kind::coal_tx_set:
        case Kind::coal_rx_set:
            return Family::coalescing;
        case Kind::unknown_command:
        case Kind::unknown_class:
            return Family::unknown_codes;
    }
    std::unreachable();
}

/// Eight seeds are few for shares of 10 and 15%. From here on, the change set has each
/// illegal share, a start near a wrap, and each family in six seeds or more. The stress
/// set is one seed, so it needs every family.
constexpr std::uint64_t kFirstSeed = 3'876;
/// The same for a card with queues, which has more families.
constexpr std::uint64_t kFirstQueueSeed = 17'023;

constexpr std::uint32_t families_of(Scope scope) {
    constexpr std::array kCount = {kFamiliesWithoutQueues, kFamiliesOfQueues, kFamilies};
    return kCount.at(std::to_underlying(scope));
}

/// 1 to 16 steps before the wrap of 32 bits.
std::uint32_t near_end(Random& random) {
    return 0U - static_cast<std::uint32_t>(random.between(1, 16));
}

std::uint32_t any_start(Random& random) { return random.percent(50) ? 0 : random.word(); }

bool nearly_full(std::size_t entries, std::uint32_t capacity) {
    return entries == capacity || entries + 1 == capacity;
}

bool table_nearly_full(const reference::Settings& settings, const reference::Limits& limits) {
    return nearly_full(settings.unicast.size(), limits.unicast) ||
           nearly_full(settings.multicast.size(), limits.multicast);
}

bool is_rss_config(const ByteString& bytes) {
    return bytes.size() > 2 && bytes[0] == 4 && bytes[1] == 1;
}

bool sets_coalescing(reference::Kind kind) { return family_of(kind) == Family::coalescing; }

/// A setting under which chains wait for each other, for a time that can end in every state
/// of a queue.
ByteString collecting_command(Random& random, reference::Kind kind) {
    constexpr std::uint32_t kLongestUs = 60'000;
    const std::uint64_t packets = random.between(2, 5);
    const std::uint64_t usecs = random.between(1, random.percent(50) ? 50 : kLongestUs);
    ByteString bytes = {6, std::uint8_t{kind == reference::Kind::coal_rx_set}};
    for (const std::uint64_t value : {packets, usecs}) {
        for (std::uint32_t shift = 0; shift < 32; shift += 8) {
            bytes.push_back(static_cast<std::uint8_t>(value >> shift));
        }
    }
    return bytes;
}

std::uint32_t one_beside(Random& random, std::size_t entries) {
    const auto count = static_cast<std::uint32_t>(entries);
    return count == 0 || random.percent(50) ? count + 1 : count - 1;
}

}  // namespace

bool Traits::has(Family family) const {
    return ((left_out >> std::to_underlying(family)) & 1U) == 0;
}

std::string to_string(const Traits& traits) {
    std::string text = std::to_string(traits.illegal_percent) + "% illegal";
    if (traits.near_wrap) {
        text += ", near a wrap";
    }
    std::string_view before = ", without ";
    for (std::uint32_t family = 0; family < kFamilies; ++family) {
        if (!traits.has(static_cast<Family>(family))) {
            text += before;
            text += kFamilyNames.at(family);
            before = ", ";
        }
    }
    return text;
}

Generator::Generator(std::uint64_t seed, Profile profile, Scope scope)
    : random_{seed + (scope >= Scope::queues ? kFirstQueueSeed : kFirstSeed)},
      profile_{profile},
      scope_{scope} {
    constexpr std::array<std::uint32_t, 3> kIllegal = {0, 10, 30};
    constexpr std::uint32_t kLeftOutPercent = 15;
    traits_.illegal_percent = random_.pick(kIllegal);
    traits_.near_wrap = random_.percent(10);
    for (std::uint32_t family = 0; family < families_of(scope); ++family) {
        traits_.left_out |= random_.percent(kLeftOutPercent) ? 1U << family : 0U;
    }
}

/// Each of them once, in a random order, then again. So a seed soon has an episode without
/// each feature, which chance alone would often leave out.
std::uint32_t Generator::feature_to_leave_out() {
    if (to_leave_out_.empty()) {
        to_leave_out_.assign(kOfCommands.begin(), kOfCommands.end());
    }
    const auto place = static_cast<std::ptrdiff_t>(random_.below(to_leave_out_.size()));
    const std::uint32_t feature = to_leave_out_[static_cast<std::size_t>(place)];
    to_leave_out_.erase(to_leave_out_.begin() + place);
    return feature;
}

/// The commands that these features and the families of the seed allow.
void Generator::collect_commands(std::uint64_t features) {
    legal_.clear();
    illegal_.clear();
    limits_.clear();
    for (const CommandChoice& choice : command_choices(features)) {
        if (!traits_.has(family_of(choice.kind))) {
            continue;
        }
        if (!choice.fault) {
            legal_.push_back(choice);
            continue;
        }
        illegal_.push_back(choice);
        for (std::uint32_t limit = 0; limit < limit_count(choice); ++limit) {
            limits_.push_back({.kind = choice.kind, .fault = choice.fault, .limit = limit});
        }
    }
}

std::uint64_t Generator::draw_features() {
    std::uint64_t features = kNeeded;
    const bool all = random_.percent(20);
    for (const std::uint32_t feature : kOptional) {
        if (random_.percent(90) || all) {
            features |= std::uint64_t{1} << feature;
        }
    }
    // Two in one episode, and most others are there.
    for (int i = 0; i < 2 && !all; ++i) {
        features &= ~(std::uint64_t{1} << feature_to_leave_out());
    }
    return features;
}

Beginning Generator::begin() {
    Beginning beginning{.features = draw_features()};
    beginning.time_us = any_start(random_);
    beginning.tbl_gen = any_start(random_);
    beginning.cc_seq = any_start(random_);
    if (traits_.near_wrap) {
        const std::uint64_t which = random_.between(1, 7);
        beginning.time_us = (which & 1U) != 0 ? near_end(random_) : beginning.time_us;
        beginning.tbl_gen = (which & 2U) != 0 ? near_end(random_) : beginning.tbl_gen;
        beginning.cc_seq = (which & 4U) != 0 ? near_end(random_) : beginning.cc_seq;
    }
    if (scope_ >= Scope::queues) {
        beginning.rings = rings();
        begin_us_ = beginning.time_us;
        now_ns_ = 0;
    }
    collect_commands(beginning.features);
    const std::uint64_t size = random_.below(10);
    if (size == 0) {
        length_ = random_.between(1, 20);
    } else {
        length_ = size < 8 ? random_.between(100, 500) : random_.between(500, 2'000);
    }
    next_id_ = 0;
    return beginning;
}

Operation Generator::next(const checks::Suite& state) {
    now_ns_ = std::max(now_ns_, state.timeline().rings.now_ns());
    Operation operation = choose(state);
    now_ns_ += operation.run_ns;
    operation.id = next_id_++;
    return operation;
}

Operation Generator::choose(const checks::Suite& state) {
    if (scope_ >= Scope::queues) {
        for (const auto special :
             {&Generator::to_deadline, &Generator::race, &Generator::meet_timer}) {
            if (auto operation = (this->*special)(state)) {
                return *std::move(operation);
            }
        }
    }
    Operation operation;
    const Kind chosen = kind(state);
    operation.action = action(chosen, state);
    operation.run_ns = run_time(chosen);
    // An old generation is switched on between passes only.
    const auto* hold = std::get_if<HoldGeneration>(&operation.action);
    if (chosen != Kind::wait && (hold == nullptr || !hold->on)) {
        place(operation, state);
    }
    return operation;
}

Generator::Kind Generator::kind(const checks::Suite& state) {
    const auto& device = state.timeline().device;
    const bool link_up = (device.value(checks::spec::reg(REG_LINK_STATE), 0).value_or(1) & 1U) != 0;
    const bool waiting = state.timeline().host.command().has_value();
    const bool held = state.timeline().host.holds_old_generation();
    const auto weight = [&](Family family, std::uint32_t value) {
        return traits_.has(family) ? value : 0;
    };
    const bool commands = !legal_.empty() || (!illegal_.empty() && traits_.illegal_percent != 0);
    // Every frame is dropped while the link is down, so it is up for most of the time.
    const std::uint32_t link_down = scope_ >= Scope::queues ? 60 : 28;
    Weights kinds = {{
        {.item = Kind::command, .weight = commands ? 300U : 0U},
        {.item = Kind::frame, .weight = weight(Family::frames, 650)},
        {.item = Kind::link, .weight = weight(Family::link, link_up ? 16 : link_down)},
        // What it shows changes at one access of a command.
        {.item = Kind::config, .weight = weight(Family::config, waiting ? 240 : 30)},
        {.item = Kind::raise, .weight = weight(Family::raised_events, 40)},
        {.item = Kind::lose, .weight = weight(Family::lost_events, 15)},
        {.item = Kind::hold, .weight = weight(Family::old_generation, held ? 100 : 15)},
        // One is always possible.
        {.item = Kind::wait, .weight = traits_.has(Family::clock_steps) ? 20U : 1U},
    }};
    if (scope_ >= Scope::queues) {
        weigh_queues(kinds, state);
    }
    return random_.weighted(std::span<const Random::Weighted<Kind>>{kinds});
}

Action Generator::action(Kind kind, const checks::Suite& state) {
    switch (kind) {
        case Kind::command:
            return scope_ >= Scope::queues ? Action{control_chain(state)}
                                           : Action{SendCommand{.bytes = command(state)}};
        case Kind::frame:
            return frame(state);
        case Kind::link: {
            const auto& device = state.timeline().device;
            return link((device.value(checks::spec::reg(REG_LINK_STATE), 0).value_or(1) & 1U) != 0);
        }
        case Kind::config:
            return ReadConfig{};
        case Kind::raise:
            return raise();
        case Kind::lose: {
            // The loss of TIMER ends in a CPU restart, which belongs to a later stage.
            constexpr std::array<std::uint32_t, 9> kEvents = {EVENT_CTRL,  EVENT_CTRL,  EVENT_CTRL,
                                                              EVENT_TABLE, EVENT_TABLE, EVENT_FATAL,
                                                              EVENT_HOST,  EVENT_LINK,  EVENT_LINK};
            if (scope_ >= Scope::queues && random_.percent(40)) {
                return LoseNext{.event = EVENT_QUEUE};
            }
            return LoseNext{.event = random_.pick(kEvents)};
        }
        case Kind::hold:
            return HoldGeneration{.on = !state.timeline().host.holds_old_generation()};
        case Kind::wait:
            return Wait{};
        default:
            return queue_action(kind, state);
    }
    std::unreachable();
}

/// One of those that this seed has drawn least often. So a seed with few illegal commands
/// still comes to nearly every limit.
CommandChoice Generator::next_limit() {
    std::uint32_t least = ~std::uint32_t{0};
    std::vector<CommandChoice> rarest;
    for (const CommandChoice& choice : limits_) {
        const std::uint32_t count = drawn_[choice];
        if (count < least) {
            least = count;
            rarest.clear();
        }
        if (count == least) {
            rarest.push_back(choice);
        }
    }
    // Missing features first, because many episodes do not allow them.
    const auto others = std::ranges::stable_partition(rarest, [](const CommandChoice& choice) {
        return choice.fault == reference::Fault::missing_feature;
    });
    if (others.begin() != rarest.begin()) {
        rarest.erase(others.begin(), others.end());
    }
    const CommandChoice choice = random_.pick(std::span<const CommandChoice>{rarest});
    ++drawn_[choice];
    return choice;
}

ByteString Generator::command(const checks::Suite& state) {
    const reference::Settings& settings = state.timeline().host.model().settings();
    const reference::Limits& limits = state.timeline().device.limits();
    const bool illegal = legal_.empty() || random_.percent(traits_.illegal_percent);
    if (illegal && !illegal_.empty()) {
        if (random_.percent(5)) {
            return wild_command(random_);
        }
        const CommandChoice choice = random_.percent(90)
                                         ? next_limit()
                                         : random_.pick(std::span<const CommandChoice>{illegal_});
        return command_bytes(random_, choice, settings, limits);
    }
    std::vector<Random::Weighted<CommandChoice>> choices;
    const bool nearly_full = table_nearly_full(settings, limits);
    for (const CommandChoice& choice : legal_) {
        // The weights of docs/verification/plan.md, Random host. More RSS_CONFIG as well,
        // because a pair change turns RSS off, and a new table shall also replace an old one.
        const bool more = (choice.kind == reference::Kind::mac_table_set && nearly_full) ||
                          (choice.kind == reference::Kind::vq_pairs_set && settings.rss) ||
                          choice.kind == reference::Kind::rss_config;
        // Nothing waits for a notification until both values are set.
        const bool collects = scope_ >= Scope::coalescing && sets_coalescing(choice.kind);
        choices.push_back({.item = choice, .weight = more || collects ? 4U : 1U});
    }
    const auto choice = random_.weighted(std::span<const Random::Weighted<CommandChoice>>{choices});
    if (scope_ >= Scope::coalescing && sets_coalescing(choice.kind) && random_.percent(60)) {
        return collecting_command(random_, choice.kind);
    }
    std::optional<ListSizes> sizes;
    if (choice.kind == reference::Kind::mac_table_set && nearly_full && random_.percent(75)) {
        // One entry shorter or longer, in one list or in both.
        const std::uint64_t which = random_.between(1, 3);
        sizes = {.unicast = static_cast<std::uint32_t>(settings.unicast.size()),
                 .multicast = static_cast<std::uint32_t>(settings.multicast.size())};
        if ((which & 1U) != 0) {
            sizes->unicast = one_beside(random_, settings.unicast.size());
        }
        if ((which & 2U) != 0) {
            sizes->multicast = one_beside(random_, settings.multicast.size());
        }
    }
    return command_bytes(random_, choice, settings, limits, sizes);
}

SendFrame Generator::frame(const checks::Suite& state) {
    const reference::Settings& settings = state.timeline().host.model().settings();
    const bool filters = !settings.promiscuous;
    const bool vlans = ((state.timeline().device.features() >> kControlVlan) & 1U) != 0;
    // A frame that begins under the old table and ends under the new one must be accepted.
    const auto& command = state.timeline().host.command();
    const bool beside_rss = command && is_rss_config(command->bytes);
    const std::array<Random::Weighted<Aim>, 5> aims = {{
        {.item = Aim::length, .weight = 18},
        {.item = Aim::mode, .weight = filters ? 25U : 0U},
        {.item = Aim::vlan, .weight = filters && vlans ? 45U : 0U},
        // With queues most of them, because only an accepted frame comes to a queue.
        {.item = Aim::accept, .weight = beside_rss || scope_ >= Scope::queues ? 200U : 32U},
        {.item = Aim::any, .weight = 15},
    }};
    const Aim aim = random_.weighted(std::span<const Random::Weighted<Aim>>{aims});
    SendFrame frame{.bytes = frame_bytes(random_, aim, settings)};
    if (random_.percent(30)) {
        frame.delay_ns = random_.below(5 * kUs);
    }
    // Zero, the longest time, or anything between, so that some frames see two banks.
    const std::uint64_t longest = checks::longest_dma_ns(profile_);
    // While a command waits, most of them take the longest, so that more meet its COMMIT.
    const std::uint64_t kind = random_.below(10);
    if (kind == 0 || (command && random_.percent(beside_rss ? 90 : 50))) {
        frame.classify_ns = longest;
    } else if (kind < 5) {
        frame.classify_ns = random_.below(longest + 1);
    } else if (kind < 8) {
        frame.classify_ns = random_.below(2 * kUs);
    }
    return frame;
}

SetLink Generator::link(bool is_up) {
    constexpr std::array<std::uint32_t, 4> kRates = {1'000'000, 2'500'000, 10'000'000, 0xFFFFFFFF};
    const bool up = random_.percent(is_up ? 50 : 90);
    if (!up) {
        return {.up = false, .rate_kbit = 0};
    }
    const auto rate =
        random_.percent(70)
            ? random_.pick(kRates)
            : static_cast<std::uint32_t>(random_.between(checks::kLowestRateKbit, 100'000'000));
    return {.up = true, .rate_kbit = rate};
}

Action Generator::raise() {
    if (random_.percent(20)) {
        const std::uint32_t queues = checks::spec::numbers(profile_).queues();
        return RaiseQueue{.queue = static_cast<std::uint32_t>(random_.below(queues))};
    }
    constexpr std::array<std::uint32_t, 7> kEvents = {
        EVENT_FATAL, EVENT_HOST, EVENT_CTRL, EVENT_TABLE, EVENT_TIMER, EVENT_MBOX, EVENT_LINK};
    return RaiseEvent{.event = random_.pick(kEvents)};
}

std::uint64_t Generator::run_time(Kind kind) {
    if (kind == Kind::wait) {
        // Mostly past the next sweep, sometimes past several.
        return random_.percent(80) ? random_.below(12 * kMs) : random_.below(60 * kMs);
    }
    const std::uint64_t length = random_.below(10);
    if (length < 4) {
        return 0;
    }
    if (length < 7) {
        return random_.below(2 * kUs);
    }
    return random_.below(length < 9 ? 50 * kUs : 300 * kUs);
}

void Generator::place(Operation& operation, const checks::Suite& state) {
    const auto& command = state.timeline().host.command();
    if (!random_.percent(command ? 80 : 40)) {
        return;
    }
    // A pass without a command has about 10 accesses. The one that executes a command has
    // about 60, one for each word that it copies, and then those of the edit.
    std::uint64_t last = random_.percent(60) ? 20 : 200;
    if (command) {
        constexpr std::size_t kCopiedBytes = 312;
        last = 60 + (std::min(command->bytes.size(), kCopiedBytes) / 4);
    }
    operation.place = Place{};
    operation.place->access = static_cast<std::uint32_t>(random_.between(1, last));
    operation.place->after = random_.percent(50);
    operation.run_ns = std::max(operation.run_ns, (operation.place->access + 1) * kAccessNs);
}

}  // namespace nic::random
