#include "host/random/player.hpp"

#include <sys/time.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <format>
#include <optional>
#include <print>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "host/checks/check.hpp"
#include "host/checks/judged.hpp"
#include "host/checks/settings_view.hpp"
#include "host/checks/spec.hpp"
#include "host/random/hash.hpp"
#include "host/random/operation.hpp"
#include "host/random/recording.hpp"
#include "interface/observation.hpp"
#include "interface/testbench.hpp"

namespace nic::random {
namespace {

/// The shutdown of host/checks/README.md: 25 ms after the end of the last frame.
constexpr std::uint64_t kShutdownNs = 25'000'000;
/// A command whose events get lost needs two sweeps at the most. Whether it was late is
/// for the checks to say. This only ends the wait.
constexpr std::uint64_t kSlotLimitNs = 100'000'000;

/// One card with its schedule.
class Table final : private Scheduler, private Observer {
  public:
    Table(const Card& card, const Beginning& beginning, Observer* recording)
        : profile_{card.profile},
          recording_{recording},
          card_{card.profile,
                PowerOn{.time_us = beginning.time_us,
                        .hw_id = {},
                        .interface_version = {},
                        .tbl_gen = beginning.tbl_gen,
                        .cc_seq = beginning.cc_seq},
                checks::Judgement{.stage = 2, .left_out = {}},
                card.make,
                this,
                this} {
        card_.suite().journal().keep_passes(false);
        card_.run_pass();
        card_.set_driver_ok(beginning.features);
    }

    [[nodiscard]] const checks::Suite& state() const { return card_.suite(); }
    /// Whether the episode ends here.
    [[nodiscard]] bool stopped() const {
        return !stuck_.empty() || !card_.suite().violations().empty();
    }
    void run(const Operation& operation);
    void shut_down();
    [[nodiscard]] Played finish(std::uint64_t steps);

  private:
    void before(const Access& access, Stimulus& stimulus) noexcept override;
    void after(const Access& access, Stimulus& stimulus) noexcept override;
    void observe(const Observation& entry) noexcept override;

    [[nodiscard]] bool slot_is_full() const {
        return card_.suite().timeline().host.command().has_value();
    }
    void act_at_place(bool after);
    void act_between_passes(const Action& action);
    void act(const Action& action);
    void wait_for_slot();
    void release_generation();

    Profile profile_;
    // Before the card, whose first entry comes from its constructor.
    Hash hash_;
    Observer* recording_;
    checks::JudgedMachine card_;
    /// The action whose place has not come yet.
    const Action* placed_ = nullptr;
    Place place_;
    std::uint64_t accesses_ = 0;
    std::uint64_t last_frame_ns_ = 0;
    /// Why the episode cannot go on. No verdict of a check.
    std::string stuck_;
};

void Table::run(const Operation& operation) {
    const std::uint64_t end_ns = card_.now_ns() + operation.run_ns;
    accesses_ = 0;
    if (operation.place) {
        placed_ = &operation.action;
        place_ = *operation.place;
    } else {
        act_between_passes(operation.action);
    }
    card_.run_until(std::max(end_ns, card_.now_ns()));
    if (placed_ != nullptr) {
        placed_ = nullptr;
        act_between_passes(operation.action);
    }
}

void Table::before(const Access& /*access*/, Stimulus& /*stimulus*/) noexcept {
    ++accesses_;
    act_at_place(false);
}

void Table::after(const Access& /*access*/, Stimulus& /*stimulus*/) noexcept { act_at_place(true); }

void Table::act_at_place(bool after) {
    if (placed_ == nullptr || place_.after != after || accesses_ < place_.access) {
        return;
    }
    if (std::holds_alternative<SendCommand>(*placed_) && slot_is_full()) {
        // The first later access at which the slot is empty.
        return;
    }
    act(*std::exchange(placed_, nullptr));
}

void Table::act_between_passes(const Action& action) {
    if (std::holds_alternative<SendCommand>(action)) {
        wait_for_slot();
        if (slot_is_full()) {
            return;
        }
    }
    act(action);
}

/// Until stage 3 the host waits for CC_DONE. A held generation would keep it waiting.
void Table::wait_for_slot() {
    if (!slot_is_full()) {
        return;
    }
    release_generation();
    const std::uint64_t limit_ns = card_.now_ns() + kSlotLimitNs;
    while (slot_is_full() && !stopped()) {
        if (card_.now_ns() >= limit_ns) {
            stuck_ = std::format("a command has no CC_DONE after {} ms", kSlotLimitNs / 1'000'000);
            return;
        }
        card_.run_pass();
    }
}

void Table::release_generation() {
    if (card_.suite().timeline().host.holds_old_generation()) {
        card_.hold_old_generation(false);
    }
}

/// Without std::visit, which may throw. The scheduler must not.
void Table::act(const Action& action) {
    if (const auto* command = std::get_if<SendCommand>(&action)) {
        card_.post_command(command->bytes);
    } else if (const auto* frame = std::get_if<SendFrame>(&action)) {
        const std::uint64_t arrival_ns = card_.now_ns() + frame->delay_ns;
        card_.receive(frame->bytes, arrival_ns, frame->classify_ns);
        last_frame_ns_ = std::max(last_frame_ns_, arrival_ns + frame->classify_ns);
    } else if (const auto* link = std::get_if<SetLink>(&action)) {
        card_.set_link(link->up, link->rate_kbit);
    } else if (std::holds_alternative<ReadConfig>(action)) {
        card_.read_config();
    } else if (const auto* event = std::get_if<RaiseEvent>(&action)) {
        card_.raise_event(event->event);
    } else if (const auto* queue = std::get_if<RaiseQueue>(&action)) {
        card_.raise_queue(queue->queue);
    } else if (const auto* loss = std::get_if<LoseNext>(&action)) {
        card_.lose_next(loss->event);
    } else if (const auto* hold = std::get_if<HoldGeneration>(&action)) {
        card_.hold_old_generation(hold->on);
    }
}

void Table::observe(const Observation& entry) noexcept {
    hash_.add(entry.number);
    hash_.add(entry.time_ns);
    hash_.add((std::uint64_t{entry.address} << 32U) | entry.value);
    hash_.add(std::to_underlying(entry.kind));
    if (recording_ != nullptr) {
        recording_->observe(entry);
    }
}

void Table::shut_down() {
    release_generation();
    card_.run_until(std::max(card_.now_ns(), last_frame_ns_) + kShutdownNs);
}

Played Table::finish(std::uint64_t steps) {
    Played played;
    played.steps = steps;
    const std::string open = card_.unfinished();
    for (const std::uint32_t offset : checks::settings_offsets(checks::spec::numbers(profile_))) {
        hash_.add(card_.active_word(offset));
    }
    const std::vector<checks::Violation> violations = card_.finish();
    played.hash = hash_.value();
    played.coverage = card_.coverage();
    for (const checks::CheckId check : kChecks) {
        if (card_.suite().idle_checks({check}).empty()) {
            played.sampled.insert(check);
        }
    }
    const auto bench =
        std::ranges::find(violations, checks::CheckId::harness, &checks::Violation::check);
    if (bench != violations.end()) {
        // Nothing can be said about the card then, whatever else was found.
        played.reason = "mistake of the test bench: " + to_string(*bench);
    } else if (!violations.empty()) {
        const checks::Violation& first = violations.front();
        played.state = State::fail;
        played.reason = to_string(first);
        played.failure = {.check = std::string{name(first.check)},
                          .rule = std::string{first.rule},
                          .field = first.field};
    } else if (!stuck_.empty()) {
        played.reason = "unfinished: " + stuck_;
    } else if (!open.empty()) {
        played.reason = "unfinished after the shutdown: " + open;
    } else if (steps == 0) {
        played.reason = "no step was executed";
    } else {
        played.state = State::pass;
    }
    return played;
}

/// Ends the process with SIGALRM if it is still there after this time. The timer belongs
/// to the whole process, so nothing is touched without a limit: libFuzzer has one too.
class Alarm {
  public:
    explicit Alarm(std::chrono::milliseconds limit) : limit_{limit} { set(limit_); }
    ~Alarm() { set(std::chrono::milliseconds{0}); }
    Alarm(const Alarm&) = delete;
    Alarm& operator=(const Alarm&) = delete;
    Alarm(Alarm&&) = delete;
    Alarm& operator=(Alarm&&) = delete;

  private:
    void set(std::chrono::milliseconds time) const {
        if (limit_.count() == 0) {
            return;
        }
        const auto seconds = std::chrono::floor<std::chrono::seconds>(time);
        const std::chrono::microseconds rest = time - seconds;
        const itimerval timer{.it_interval = {},
                              .it_value = {.tv_sec = seconds.count(), .tv_usec = rest.count()}};
        (void)::setitimer(ITIMER_REAL, &timer, nullptr);
    }

    std::chrono::milliseconds limit_;
};

/// Runs a part of an episode in which the card acts. Nobody can tell whether the card or
/// the test bench is to blame for an exception from there, so it counts as a crash.
template <typename Part>
auto on_card(const Card& card, const Part& part) {
    try {
        const Alarm alarm{card.step_limit};
        return part();
    } catch (const std::exception& error) {
        std::println(stderr, "exception while the card ran: {}", error.what());
        std::abort();
    }
}

bool is_digit(char letter) { return letter >= '0' && letter <= '9'; }

bool is_hexadecimal(char letter) {
    return is_digit(letter) || (letter >= 'a' && letter <= 'f') || (letter >= 'A' && letter <= 'F');
}

/// Replaces each decimal number, and the number behind `hash`, by `#`.
std::string without_numbers(std::string_view text) {
    constexpr std::string_view kPrefix = "0x";
    constexpr std::string_view kHash = "hash ";
    std::string result;
    while (!text.empty()) {
        std::size_t size = 1;
        if (text.starts_with(kPrefix)) {
            const auto* const end =
                std::ranges::find_if_not(text.substr(kPrefix.size()), is_hexadecimal);
            size = static_cast<std::size_t>(end - text.begin());
            result += result.ends_with(kHash) ? "#" : text.substr(0, size);
        } else if (is_digit(text.front())) {
            size =
                static_cast<std::size_t>(std::ranges::find_if_not(text, is_digit) - text.begin());
            // A digit at the end of a word is part of a name, such as TCPv4.
            const bool in_word = !result.empty() && std::string_view{" -"}.find(result.back()) ==
                                                        std::string_view::npos;
            result += in_word ? text.substr(0, size) : "#";
        } else {
            result += text.front();
        }
        text.remove_prefix(size);
    }
    return result;
}

}  // namespace

Failure signature(const Failure& failure) {
    return {.check = failure.check, .rule = failure.rule, .field = without_numbers(failure.field)};
}

Played play(const Card& card, const Beginning& beginning, const Source& source,
            const Listener& listener) {
    std::optional<Recording> recording;
    if (card.save) {
        recording.emplace(*card.save);
    }
    Table table =
        on_card(card, [&] { return Table{card, beginning, recording ? &*recording : nullptr}; });
    std::uint64_t steps = 0;
    while (!table.stopped()) {
        const std::optional<Operation> operation = source(table.state());
        if (!operation) {
            on_card(card, [&] { table.shut_down(); });
            break;
        }
        if (listener) {
            listener(*operation);
        }
        on_card(card, [&] { table.run(*operation); });
        ++steps;
    }
    Played played = on_card(card, [&] { return table.finish(steps); });
    if (recording) {
        recording->finish();
    }
    return played;
}

Played play(const Card& card, const Episode& episode) {
    std::size_t place = 0;
    return play(card, episode.beginning, [&](const checks::Suite&) -> std::optional<Operation> {
        return place == episode.operations.size() ? std::nullopt
                                                  : std::optional{episode.operations[place++]};
    });
}

}  // namespace nic::random
