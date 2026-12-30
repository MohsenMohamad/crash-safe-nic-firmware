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
#include <memory>
#include <optional>
#include <print>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "host/checks/check.hpp"
#include "host/checks/device_view.hpp"
#include "host/checks/judged.hpp"
#include "host/checks/settings_view.hpp"
#include "host/checks/spec.hpp"
#include "host/random/driver.hpp"
#include "host/random/hash.hpp"
#include "host/random/operation.hpp"
#include "host/random/recording.hpp"
#include "host/reference/ring.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"

namespace nic::random {
namespace {

/// The shutdown of host/checks/README.md: 25 ms after the end of the last frame.
constexpr std::uint64_t kShutdownNs = 25'000'000;
/// A command or a reset whose events get lost needs two sweeps more at the most. Whether it
/// was late is for the checks to say. This only ends the wait.
constexpr std::uint64_t kWaitLimitNs = 100'000'000;

/// The longest way of a queue to HALTED, and of a command that sticks at each step, with
/// some lost events. Behind it the checks have reported whatever is late.
constexpr std::uint64_t kQueueShutdownNs = 150'000'000;

/// A command that is older has waited for an old generation.
constexpr std::uint64_t kOldCommandNs = 40'000'000;

/// What decides about a queue command.
constexpr std::uint32_t kForce = 6;

checks::Judgement judgement(const Beginning& beginning) {
    return beginning.rings ? checks::Judgement{.stage = 3, .part = 2, .left_out = {}}
                           : checks::Judgement{.stage = 2, .left_out = {}};
}

/// One card with its schedule.
class Table final : private Scheduler, private Observer {
  public:
    Table(const Card& card, const Beginning& beginning, Observer* recording)
        : profile_{card.profile},
          recording_{recording},
          latencies_{card.profile, beginning.rings.value_or(RingPlan{}).latencies},
          card_{card.profile,
                PowerOn{.time_us = beginning.time_us,
                        .hw_id = {},
                        .interface_version = {},
                        .tbl_gen = beginning.tbl_gen,
                        .cc_seq = beginning.cc_seq,
                        .timing = beginning.rings ? &latencies_ : nullptr},
                judgement(beginning),
                card.make,
                this,
                this} {
        card_.suite().journal().keep_passes(false);
        card_.run_pass();
        if (beginning.rings) {
            driver_ =
                std::make_unique<Driver>(checks::spec::numbers(card.profile), *beginning.rings);
        }
        start({.features = beginning.features});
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
    void add_queue_counts(Played& played) const;
    void before(const Access& access, Stimulus& stimulus) noexcept override;
    void after(const Access& access, Stimulus& stimulus) noexcept override;
    void observe(const Observation& entry) noexcept override;

    [[nodiscard]] bool slot_is_full() const {
        return card_.suite().timeline().host.command().has_value();
    }
    void act_at_place(bool after);
    void act_between_passes(const Action& action);
    [[nodiscard]] bool nears_deadline() const;
    [[nodiscard]] bool must_wait(const Action& action) const;
    void act(const Action& action);
    void act_on_queue(const Action& action);
    [[nodiscard]] bool has_waiting_frame(std::uint32_t queue) const;
    [[nodiscard]] bool has_command(std::uint32_t queue) const;
    [[nodiscard]] bool frees_place(const FinishDma& finish) const;
    void offer(const OfferChains& chains);
    void start(const BringUp& start);
    void enable(const SetEnable& enable);
    [[nodiscard]] const checks::DeviceView& device() const {
        return card_.suite().timeline().device;
    }
    void wait_for(const Action& action);
    void release_generation();
    void count(const Observation& entry);

    Profile profile_;
    // Before the card, whose first entry comes from its constructor.
    Hash hash_;
    Observer* recording_;
    // The card keeps pointers to these two.
    Latencies latencies_;
    std::unique_ptr<Driver> driver_;  ///< Only with queues.
    checks::JudgedMachine card_;
    /// The action whose place has not come yet.
    const Action* placed_ = nullptr;
    Place place_;
    std::uint64_t accesses_ = 0;
    std::uint64_t last_frame_ns_ = 0;
    std::uint64_t resets_ = 0;
    std::uint64_t forced_stops_ = 0;
    /// The last write was FORCE.
    bool forces_ = false;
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
    if (placed_ == nullptr || accesses_ < place_.access) {
        return;
    }
    // The wire and the queues choose behind everything of this time. So the end of an
    // operation never comes at the same time as a write behind it.
    const bool behind = place_.after || std::holds_alternative<FinishDma>(*placed_);
    if (behind != after) {
        return;
    }
    const bool too_near = std::holds_alternative<FinishDma>(*placed_) && nears_deadline();
    if (must_wait(*placed_) || too_near) {
        // The first later access at which it is possible.
        return;
    }
    act(*std::exchange(placed_, nullptr));
}

void Table::act_between_passes(const Action& action) {
    wait_for(action);
    if (must_wait(action)) {
        return;
    }
    act(action);
    if (std::holds_alternative<FinishDma>(action)) {
        // The wire and the queues choose behind everything of this time. So the next action
        // comes at another one, and it does not matter when a card lets them choose.
        card_.run_until(card_.now_ns() + 1);
    }
}

/// Whether this pass begins so shortly before the deadline of a queue that the checks count
/// it as one behind it. They then expect no call of the reconciler in the pass that really is
/// behind it, if they have seen the queue in HALTED now.
bool Table::nears_deadline() const {
    const checks::Timeline& timeline = card_.suite().timeline();
    const auto now = timeline.cpu.pass_time();
    const auto deadline = timeline.reconciler.earliest_deadline();
    return now && deadline && !checks::spec::reached(*now, *deadline) &&
           checks::spec::reached(*now + checks::spec::kDeadlineToleranceUs, *deadline);
}

/// A command needs an empty slot, and the start of a driver the end of the reset.
bool Table::must_wait(const Action& action) const {
    if (std::holds_alternative<SendCommand>(action)) {
        return slot_is_full();
    }
    return std::holds_alternative<BringUp>(action) && device().reset_requested();
}

/// A held generation would keep the card from getting there.
void Table::wait_for(const Action& action) {
    if (!must_wait(action)) {
        return;
    }
    release_generation();
    const std::uint64_t limit_ns = card_.now_ns() + kWaitLimitNs;
    while (must_wait(action) && !stopped()) {
        if (card_.now_ns() >= limit_ns) {
            stuck_ =
                std::format("{} after {} ms",
                            std::holds_alternative<BringUp>(action) ? "a reset has no RESET_DONE"
                                                                    : "a command has no CC_DONE",
                            kWaitLimitNs / 1'000'000);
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
    } else if (driver_) {
        act_on_queue(action);
    }
}

/// What a legal driver could not do now does nothing.
void Table::act_on_queue(const Action& action) {
    if (const auto* chains = std::get_if<OfferChains>(&action)) {
        offer(*chains);
    } else if (const auto* doorbell = std::get_if<RingDoorbell>(&action)) {
        card_.ring_doorbell(doorbell->queue);
    } else if (const auto* quiet = std::get_if<SetQuiet>(&action)) {
        driver_->set_quiet(quiet->queue, quiet->on);
    } else if (const auto* change = std::get_if<SetEnable>(&action)) {
        enable(*change);
    } else if (std::holds_alternative<RequestReset>(action)) {
        if (!device().reset_requested()) {
            card_.request_reset();
        }
    } else if (const auto* again = std::get_if<BringUp>(&action)) {
        if (!device().driver_ok()) {
            start(*again);
        }
    } else if (const auto* stick = std::get_if<Stick>(&action)) {
        latencies_.stick({stick->chain, stick->step});
    } else if (const auto* finish = std::get_if<FinishDma>(&action)) {
        if (latencies_.is_under_way({finish->chain, finish->step}) && !frees_place(*finish)) {
            card_.finish_dma(finish->chain, finish->step);
        }
    }
}

/// Whether a TX queue in RUN has a chain that it has not fetched.
bool Table::has_waiting_frame(std::uint32_t queue) const {
    return queue % 2 == 1 && queue < 2 * device().numbers().pairs &&
           device().queue_state(queue) == checks::spec::kRun &&
           driver_->offered(queue) != card_.suite().timeline().rings.queues().at(queue).next;
}

/// Whether the control queue has a command that is not over.
bool Table::has_command(std::uint32_t queue) const {
    const auto& at = card_.suite().timeline().rings.queues().at(queue);
    return queue == 2 * device().numbers().pairs &&
           (!at.chains.empty() || driver_->offered(queue) != at.next);
}

/// Whether this can end a chain while another one waits for its place. The device may look
/// at that one a moment later at the same time, but its registers are compared at once.
bool Table::frees_place(const FinishDma& finish) const {
    const auto& rings = card_.suite().timeline().rings;
    for (std::uint32_t queue = 1; queue < rings.queues().size(); queue += 2) {
        if (rings.chain(queue, finish.chain) != nullptr) {
            return has_waiting_frame(queue);
        }
    }
    return false;
}

void Table::offer(const OfferChains& chains) {
    const bool beyond = chains.cause == std::to_underlying(reference::Cause::pending_count);
    // A device that waits for tokens keeps what it has read. Whether a doorbell makes it read
    // the index again is open, so no wrong one comes while a chain waits. A command must not
    // meet it either: given up and offered again, it stays behind the error.
    const bool open = beyond && (has_waiting_frame(chains.queue) || has_command(chains.queue));
    if (device().driver_ok() && !open && driver_->offer(chains) && chains.kick) {
        card_.ring_doorbell(chains.queue);
    }
}

/// The driver starts, with new rings if there are any.
void Table::start(const BringUp& start) {
    if (driver_) {
        card_.set_memory(driver_->new_rings());
    }
    for (std::uint32_t queue = 0; driver_ && queue < device().numbers().queues(); ++queue) {
        if (device().host_enabled(queue)) {
            card_.set_host_enable(queue, false);
        }
        card_.set_ring(queue, driver_->start(queue));
        if (((start.left_off >> queue) & 1U) == 0) {
            card_.set_host_enable(queue, true);
        }
    }
    card_.set_driver_ok(start.features);
}

void Table::enable(const SetEnable& enable) {
    if (device().host_enabled(enable.queue) == enable.on) {
        return;
    }
    // The checks count the time of a command from its first moment in the slot again when its
    // queue comes back, also what an old generation has cost.
    const auto& command = card_.suite().timeline().host.command();
    if (command && command->posted_ns + kOldCommandNs < card_.now_ns() &&
        enable.queue == 2 * device().numbers().pairs) {
        return;
    }
    const std::uint32_t state = device().queue_state(enable.queue);
    // Before the host lets the queue run again, nobody looks at a ring that rests.
    if (enable.repair && enable.on &&
        (state == checks::spec::kHalted || state == checks::spec::kDisabled)) {
        driver_->repair(enable.queue);
    }
    card_.set_host_enable(enable.queue, enable.on);
}

void Table::observe(const Observation& entry) noexcept {
    hash_.add(entry.number);
    hash_.add(entry.time_ns);
    hash_.add((std::uint64_t{entry.address} << 32U) | entry.value);
    hash_.add(std::to_underlying(entry.kind));
    if (recording_ != nullptr) {
        recording_->observe(entry);
    }
    if (driver_) {
        hash_.add(entry.guest);
        latencies_.observe(entry);
        count(entry);
    }
}

/// The checks have seen the entry already.
void Table::count(const Observation& entry) {
    if (entry.kind == Observed::refused) {
        forced_stops_ -= forces_ ? 1 : 0;
        forces_ = false;
    } else if (entry.kind == Observed::write) {
        const auto queue = checks::spec::queue_register(entry.address, device().numbers().queues());
        forces_ = queue && queue->offset == REG_Q_CMD && entry.value == kForce;
        forced_stops_ += forces_ ? 1 : 0;
        const bool resets = entry.address == checks::spec::reg(REG_RESET_DONE);
        resets_ += resets && !device().reset_requested() ? 1 : 0;
    }
}

void Table::shut_down() {
    release_generation();
    if (driver_) {
        latencies_.stick_no_more();
        // The other half of them ends by FORCE.
        if (const auto stuck = latencies_.stuck(); stuck && stuck->first % 2 == 0) {
            act_between_passes(FinishDma{.chain = stuck->first, .step = stuck->second});
        }
        // No new frame leaves. A slow limiter would let them go long after this.
        for (std::uint32_t queue = 1; queue < 2 * device().numbers().pairs; queue += 2) {
            enable({.queue = queue, .on = false});
        }
    }
    card_.run_until(std::max(card_.now_ns(), last_frame_ns_) +
                    (driver_ ? kQueueShutdownNs : kShutdownNs));
    if (driver_) {
        card_.expect_shutdown();
    }
}

void Table::add_queue_counts(Played& played) const {
    played.queue_bins = card_.queue_coverage().bins();
    const reference::Counters& counters = card_.suite().timeline().rings.counters();
    const bool passed = card_.suite().violations().empty();
    for (const auto& [name, counter] : kQueueDrops) {
        played.queue_activity[std::string{name}] = passed ? counters.value(counter) : 0;
    }
    played.queue_activity[std::string{kResets}] = passed ? resets_ : 0;
    played.queue_activity[std::string{kForcedStops}] = passed ? forced_stops_ : 0;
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
    if (driver_) {
        add_queue_counts(played);
    }
    for (const checks::CheckId check : checks_of(driver_ != nullptr)) {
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
