#include "host/explore/world.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "host/checks/bank.hpp"
#include "host/checks/invariants.hpp"
#include "host/checks/spec.hpp"
#include "host/explore/firmware_words.hpp"
#include "host/explore/follower.hpp"
#include "host/explore/openings.hpp"
#include "host/explore/path.hpp"
#include "host/explore/plan.hpp"
#include "host/explore/relevant.hpp"
#include "host/explore/subject.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/settings.h"
#include "interface/testbench.hpp"
namespace nic::explore {
namespace {

namespace spec = checks::spec;
using Kind = Event::Kind;
using Progress = Follower::Progress;

constexpr Profile kProfile = Profile::small;
/// An unused time holds 0, which is then long over, and an unused number is never CC_SEQ.
constexpr std::uint32_t kFirstTimeUs = 1'000'000;
constexpr std::uint32_t kFirstNumber = 1;
/// Longer than any step, so the timer of the card cannot end in one. LOP-04 ends a pass
/// after 100 us.
constexpr std::uint32_t kTimerMarginUs = 200;
/// Between these two ages the time that a step takes could decide whether an operation sticks.
constexpr std::uint32_t kYoungUs = kStuckUs - 1'000;
constexpr std::uint32_t kSurelyStuckUs = kStuckUs + 100;
/// The age of the oldest operation of a queue behind the event. The others began later.
constexpr std::uint32_t kOldUs = kStuckUs + 1'000;
/// How far time moves at once while operations grow old. The timer of the card is later.
constexpr std::uint32_t kStrideUs = 6'000;
constexpr std::uint64_t kFeatures =
    (std::uint64_t{spec::kFeaturesHigh} << 32U) | spec::kFeaturesLow;

constexpr std::uint32_t kLinkRateKbit = 10'000'000;

constexpr std::uint32_t kUnusedUsecs = 0x5EED0000;

/// A frame for the address of the card at power-on, without data.
constexpr std::array<std::uint8_t, 14> kFrame = {0x02, 0x4E, 0x49, 0x43, 0x00, 0x01, 0x02,
                                                 0x00, 0x00, 0x00, 0x00, 0x02, 0x08, 0x00};

// The duties of host/checks/reachability.hpp.
constexpr std::uint64_t kPass = 1;
constexpr std::uint32_t kFirstFinish = 1;
constexpr std::uint32_t kFirstCoalescing = 10;
constexpr std::uint32_t kFirstDeadline = 20;
constexpr std::size_t kMostWords = 64 - kFirstDeadline;

std::uint64_t duty(const Event& event) {
    switch (event.kind) {
        case Kind::finish:
            return event.place >= Event::kFenced ? 0
                                                 : std::uint64_t{1} << (kFirstFinish + event.queue);
        case Kind::coalescing:
            return std::uint64_t{1} << (kFirstCoalescing + event.queue);
        case Kind::deadline:
            return std::uint64_t{1} << (kFirstDeadline + event.what);
        default:
            return 0;
    }
}

/// Queue pair `p` has the RX queue 2`p` and the TX queue 2`p` + 1.
bool is_transmit(std::uint32_t queue) { return queue % 2 == 1; }

void mix(std::uint64_t& hash, std::uint64_t value) {
    hash = (hash ^ value) * 0x9FB21C651E98DF25;
    hash ^= hash >> 29U;
}

/// Whether states with equal keys may differ in the value of this access.
bool varies(std::uint32_t address, std::uint32_t queues) {
    if (const auto queue = spec::queue_register(address, queues)) {
        return queue->offset == REG_Q_AGE_US || queue->offset == REG_Q_BYTES;
    }
    switch (address) {
        case spec::reg(REG_TIME_US):
        case spec::reg(REG_TIME_S):
        case spec::reg(REG_TIMER_CMP):
        case spec::reg(REG_CC_SEQ):
        case spec::reg(REG_CC_DONE):
        case spec::reg(REG_TBL_GEN):
        case spec::reg(REG_TBL_OLDEST):
            return true;
        default:
            return address - RETAINED_BASE < RETAINED_SIZE;
    }
}

}  // namespace

World::World(const Plan& plan, const MakeSubject& make)
    : plan_{plan},
      numbers_{spec::numbers(kProfile)},
      guest_{numbers_.queues()},
      follower_{numbers_.queues()},
      rules_{kProfile},
      backlog_(numbers_.queues()),
      openings_{plan_, numbers_, follower_} {
    PowerOn options;
    options.time_us = kFirstTimeUs;
    options.cc_seq = kFirstNumber;
    options.timing = this;
    subject_ = make(kProfile, options, *this, *this);
    words_ = std::make_unique<FirmwareWords>(*subject_);
    if (words_->size() > kMostWords) {
        throw std::length_error{"the firmware has more varying words than the explorer can name"};
    }
    const std::vector<GuestRegion> regions = guest_.regions();
    machine().set_memory(regions);
    for (std::uint32_t queue = 0; queue < numbers_.queues(); ++queue) {
        machine().set_ring(queue, Guest::ring(queue));
    }
    for (const std::uint32_t queue : plan.queues) {
        machine().set_host_enable(queue, true);
    }
    machine().set_host_enable(control_queue(), true);
    // The shortest frame then leaves within one access (67 ns), so no state has to tell how much
    // of a frame is left.
    machine().set_link(true, kLinkRateKbit);
    machine().set_driver_ok(kFeatures);
    execute_prefix();
}

/// Every operation ends at once, and nothing comes between.
void World::come_to_rest() {
    constexpr int kMostSteps = 1'000;
    for (int i = 0; i < kMostSteps; ++i) {
        const std::vector<Event> all = events();
        const auto finish = std::ranges::find(all, Kind::finish, &Event::kind);
        if (finish != all.end()) {
            (void)run({.pass = false, .choices = {{.access = 0, .event = *finish}}});
        } else if (pass_is_due()) {
            (void)run({.pass = true, .choices = {}});
        } else {
            break;
        }
        settle_words();
    }
}

void World::execute_prefix() {
    for (const HostChange& change : plan_.prefix) {
        come_to_rest();
        offer_command(change, machine());
        commands_.push_back(0);
    }
    if (!plan_.prefix.empty()) {
        come_to_rest();
    }
}

void World::learn_settings() {
    const auto start = save();
    come_to_rest();
    std::vector<std::shared_ptr<const Saved>> left = {save()};
    while (!left.empty()) {
        const auto here = std::move(left.back());
        left.pop_back();
        restore(*here);
        for (const Event& event : events()) {
            if (event.kind == Kind::change) {
                restore(*here);
                (void)run({.pass = false, .choices = {{.access = 0, .event = event}}});
                come_to_rest();
                left.push_back(save());
            }
        }
    }
    restore(*start);
}

std::vector<std::uint32_t> World::show_unused_settings(std::uint32_t number) const {
    checks::BankWords words = checks::read_bank(machine(), numbers_);
    // No command of a plan has such a time.
    words.at((SET_COALESCING + std::uint32_t{SET_MAX_USECS}) / sizeof(std::uint32_t)) =
        kUnusedUsecs + number;
    checks::Invariants rules = rules_;
    rules.show_bank(words);
    return rules.key();
}

std::uint32_t World::queue_register(std::uint32_t queue, std::uint32_t offset) const {
    return machine().peek(REG_QUEUE_BASE + (queue * REG_QUEUE_STRIDE) + offset);
}

std::uint32_t World::now_us() const { return machine().peek(REG_TIME_US); }

std::shared_ptr<const World::Saved> World::save() const {
    return std::make_shared<const Saved>(Saved{.machine = machine().save(),
                                               .memory = guest_.bytes(),
                                               .follower = follower_,
                                               .rules = rules_,
                                               .changes = changes_,
                                               .losses = losses_,
                                               .armed = armed_,
                                               .commands = commands_,
                                               .ages = ages_,
                                               .arriving = arriving_,
                                               .backlog = backlog_,
                                               .expired = expired_,
                                               .started = started_});
}

void World::restore(const Saved& saved) {
    machine().restore(*saved.machine);
    guest_.restore(saved.memory);
    follower_ = saved.follower;
    rules_ = saved.rules;
    changes_ = saved.changes;
    losses_ = saved.losses;
    armed_ = saved.armed;
    commands_ = saved.commands;
    ages_ = saved.ages;
    arriving_ = saved.arriving;
    backlog_ = saved.backlog;
    expired_ = saved.expired;
    started_ = saved.started;
}

// Steps

World::Result World::run(const Step& step, bool every_access) {
    script_.step = &step;
    script_.next = 0;
    script_.access = 0;
    script_.starts = !started_;
    script_.every_access = every_access;
    raised_ = 0;
    script_.values = 0;
    script_.result = {};
    const std::uint32_t passes = follower_.passes();
    if (step.pass) {
        openings_.begin(stimuli(), every_access);
        started_ = true;
        script_.result.done = kPass;
        machine().run_pass();
        if (script_.next != step.choices.size() && !script_.result.broken) {
            script_.result.broken = "HARNESS: the pass has fewer accesses than its events need";
        }
        script_.result.openings = openings_.take(changes_ < plan_.most_changes);
        settle_wire();
    } else {
        apply(step.choices.at(0).event, machine());
        script_.result.done = duty(step.choices.at(0).event);
        if (started_ && follower_.waits()) {
            // What the event has made due happens now. If it wakes the firmware, the pass is a
            // step of its own.
            if (machine().peek(REG_EV_PENDING) == 0) {
                machine().run_until(machine().now_ns() + 1);
            }
            settle_wire();
            if (follower_.passes() != passes && step.choices.at(0).event.kind != Kind::age) {
                script_.result.broken = "HARNESS: an event was followed by a pass";
            }
        }
    }
    script_.step = nullptr;
    show_states();
    judge();
    return std::move(script_.result);
}

void World::show_states() {
    for (std::uint32_t queue = 0; queue < numbers_.queues(); ++queue) {
        const std::uint32_t state = queue_register(queue, REG_Q_STATE);
        follower_.show_state(queue, state);
        if (state != spec::kRun && state != spec::kError) {
            expired_ &= ~(1U << queue);
        }
    }
    if (started_ && host_state() == 0) {
        // The reset is over, and the card forgets the old rings.
        forget_rings();
    }
}

void World::forget_rings() {
    commands_.clear();
    std::ranges::fill(backlog_, 0);
    expired_ = 0;
}

bool World::leaves(const Follower::Chain& chain) {
    return chain.steps[std::to_underlying(DmaStep::data)] == Progress::over &&
           chain.steps[std::to_underlying(DmaStep::element)] == Progress::none;
}

bool World::wire_wakes() const {
    // The chain of the frame is the last one, so the queue becomes HALTED.
    return std::ranges::any_of(plan_.queues, [&](std::uint32_t queue) {
        const Follower::Queue& at = follower_.queues().at(queue);
        return is_transmit(queue) && at.state == spec::kAborting && at.chains.size() == 1 &&
               leaves(at.chains.front());
    });
}

void World::settle_wire() {
    const auto is_busy = [&] {
        return std::ranges::any_of(plan_.queues, [&](std::uint32_t queue) {
            // Frames leave in the order of their chains.
            const auto& chains = follower_.queues().at(queue).chains;
            const auto first =
                std::ranges::find(chains, Progress::none, [](const Follower::Chain& chain) {
                    return chain.steps[std::to_underlying(DmaStep::element)];
                });
            return is_transmit(queue) && first != chains.end() && leaves(*first);
        });
    };
    constexpr int kMostFrames = 100;
    for (int i = 0; !pass_is_due() && is_busy() && !script_.result.broken; ++i) {
        machine().run_until(machine().next_due_ns() + 1);
        if (i == kMostFrames) {
            script_.result.broken = "HARNESS: a frame does not leave";
        }
    }
}

void World::judge() {
    if (script_.result.broken) {
        return;
    }
    if (const auto& fault = follower_.fault()) {
        script_.result.broken =
            "HARNESS: a fault in the record at entry " + std::to_string(fault->number);
        return;
    }
    if (!rules_.broken()) {
        // The time has moved behind the last access of a pass.
        checks::Invariants last = rules_;
        if (follower_.waits()) {
            last.finish(machine().now_ns());
        }
        if (last.broken()) {
            script_.result.broken = checks::to_string(*last.broken());
        }
        return;
    }
    script_.result.broken = checks::to_string(*rules_.broken());
}

/// The queue on which the card has done something.
std::optional<std::uint32_t> World::acts_on(const Observation& entry) const {
    switch (entry.kind) {
        case Observed::available_index:
        case Observed::fetch:
        case Observed::dma_begin:
        case Observed::dma_end:
        case Observed::used_element:
        case Observed::used_index:
        case Observed::available_flags:
        case Observed::discard:
            return entry.address;
        case Observed::classify_begin:
        case Observed::classify_end:
            return plan_.queues.front();
        default:
            return std::nullopt;
    }
}

void World::observe(const Observation& entry) noexcept {
    follower_.observe(entry);
    rules_.observe(entry);
    if (entry.kind != Observed::read && (entry.kind != Observed::write ||
                                         !concerns_only_the_firmware({.address = entry.address}))) {
        openings_.expect_others();
    }
    if (const auto queue = acts_on(entry)) {
        openings_.act(*queue);
    }
    if (entry.kind == Observed::used_index && entry.address == control_queue() &&
        !commands_.empty()) {
        commands_.erase(commands_.begin());
    } else if (entry.kind == Observed::classify_begin) {
        --arriving_;
    } else if (entry.kind == Observed::fetch && backlog_.at(entry.address) != 0) {
        --backlog_[entry.address];
    } else if (entry.kind == Observed::discard) {
        ++backlog_.at(entry.address);
    } else if (entry.kind == Observed::available_flags) {
        expired_ &= ~(1U << entry.address);
    } else if (entry.kind == Observed::lost || entry.kind == Observed::pending) {
        const bool of_queues = entry.address == spec::reg(REG_QUEUE_PENDING);
        const std::uint32_t events = of_queues ? spec::bit(EVENT_QUEUE) : entry.value;
        raised_ |= events;
        if (entry.kind == Observed::lost) {
            // DEV-04: only one change is lost.
            armed_ &= ~events;
        }
    }
}

void World::before(const Access& /*access*/, Stimulus& /*stimulus*/) noexcept {}

void World::after(const Access& access, Stimulus& stimulus) noexcept {
    if (rules_.wants_bank()) {
        rules_.show_bank(stimulus);
    }
    if (const auto queue = spec::queue_register(access.address, numbers_.queues());
        queue && queue->offset == REG_Q_CMD) {
        follower_.show_state(queue->queue, queue_register(queue->queue, REG_Q_STATE));
    }
    if (script_.step == nullptr) {
        return;
    }
    Result& result = script_.result;
    ++result.accesses;
    const bool traces = access.address - RETAINED_BASE < RETAINED_SIZE;
    mix(result.accesses_hash, traces ? RETAINED_BASE : access.address);
    mix(result.accesses_hash,
        varies(access.address, numbers_.queues()) ? 0 : std::uint64_t{access.value} + 1);

    if (openings_.see(access, machine().peek(REG_TBL_GEN), changes_ < plan_.most_changes)) {
        mix(script_.values, (std::uint64_t{access.address} << 32U) | access.value);
        mix(script_.values, script_.access);
    }
    const std::vector<Choice>& choices = script_.step->choices;
    std::optional<Event> last;
    while (script_.next < choices.size() && choices[script_.next].access == script_.access) {
        last = choices[script_.next++].event;
        result.done |= duty(*last);
        apply(*last, stimulus);
    }
    if (last && script_.next == choices.size()) {
        result.middle = key_with(script_.values, false);
    }
    const auto possible = [&] { return stimuli(); };
    if (script_.next == choices.size()) {
        openings_.look(access, last, possible);
    } else {
        openings_.skip(possible);
    }
    const Event frame{.kind = Kind::frame,
                      .queue = static_cast<std::uint8_t>(plan_.queues.front())};
    if (script_.access == 0 && !script_.starts && depend(access, frame, 0, numbers_)) {
        result.broken = "HARNESS: the first access of a pass depends on a frame";
    }
    ++script_.access;
    raised_ = 0;
}

std::uint64_t World::latency_ns(std::uint32_t /*queue*/, std::uint64_t /*chain*/,
                                DmaStep /*step*/) noexcept {
    return STUCK;
}

// Events

void World::stop_changes() {
    plan_.most_changes = 0;
    plan_.most_losses = 0;
    plan_.most_ages = 0;
}

bool World::is_of_the_card(const Event& event) {
    return event.kind == Kind::finish || event.kind == Kind::coalescing ||
           event.kind == Kind::deadline;
}

bool World::pass_is_due() const {
    return !started_ || !follower_.waits() || machine().peek(REG_EV_PENDING) != 0 || wire_wakes();
}

/// Whether a coalescing timer runs.
bool World::collects(std::uint32_t queue) const {
    const Follower::Queue& at = follower_.queues().at(queue);
    if (at.unreported == 0 || (expired_ & (1U << queue)) != 0 || !at.fetches()) {
        return false;
    }
    const std::uint32_t place = SET_COALESCING + (queue * SET_COALESCING_STRIDE);
    return machine().active_word(place + SET_MAX_PACKETS) != 0 &&
           machine().active_word(place + SET_MAX_USECS) != 0;
}

void World::add_finishes(std::uint32_t queue, std::vector<Event>& events) const {
    const auto add = [&](std::size_t place, std::size_t step) {
        events.push_back({.kind = Kind::finish,
                          .queue = static_cast<std::uint8_t>(queue),
                          .place = static_cast<std::uint8_t>(place),
                          .what = static_cast<std::uint8_t>(step)});
    };
    const Follower::Queue& at = follower_.queues().at(queue);
    for (std::size_t place = 0; place < at.chains.size(); ++place) {
        const auto& steps = at.chains[place].steps;
        for (std::size_t step = 0; step < steps.size(); ++step) {
            // Elements and indices end in their order (DEV-10).
            const bool waits =
                (step >= 2 && place != 0) || (step == 3 && steps[2] != Progress::over);
            if (Follower::is_under_way(steps.at(step)) && !waits) {
                add(place, step);
            }
        }
    }
    for (std::size_t place = 0; place < at.fenced.size(); ++place) {
        const auto& steps = at.fenced[place].steps;
        for (std::size_t step = 0; step < steps.size(); ++step) {
            if (Follower::is_under_way(steps.at(step))) {
                add(Event::kFenced + place, step);
            }
        }
    }
}

std::uint8_t World::queue_of(const HostChange& change) const {
    switch (change.kind) {
        case HostChange::Kind::command:
            return static_cast<std::uint8_t>(control_queue());
        case HostChange::Kind::stop:
        case HostChange::Kind::enable:
            return change.queue;
        default:
            return Event::kWholeCard;
    }
}

bool World::is_possible(const HostChange& change) const {
    const bool active = host_state() == spec::kDriverOk;
    switch (change.kind) {
        case HostChange::Kind::command:
            return active && commands_.size() < plan_.most_commands &&
                   follower_.queues().back().state == spec::kRun;
        case HostChange::Kind::reset:
            return active;
        case HostChange::Kind::start:
            return host_state() == 0;
        case HostChange::Kind::stop:
            return active && queue_register(change.queue, REG_Q_HOST) == 1;
        case HostChange::Kind::enable:
            return active && queue_register(change.queue, REG_Q_HOST) == 0;
    }
    return false;
}

std::vector<Event> World::stimuli() const {
    std::vector<Event> events;
    if (!started_) {
        return events;
    }
    const auto add = [&](Kind kind, std::size_t queue, std::size_t place, std::size_t what) {
        events.push_back({.kind = kind,
                          .queue = static_cast<std::uint8_t>(queue),
                          .place = static_cast<std::uint8_t>(place),
                          .what = static_cast<std::uint8_t>(what)});
    };
    const std::uint32_t receives = plan_.queues.front();
    const auto& queues = follower_.queues();
    const bool active = host_state() == spec::kDriverOk;
    if (active && queues.at(receives).state == spec::kRun &&
        queues.at(receives).chains.size() + arriving_ < plan_.most_received) {
        add(Kind::frame, receives, 0, 0);
    }
    for (std::size_t queue = 0; queue < queues.size(); ++queue) {
        add_finishes(static_cast<std::uint32_t>(queue), events);
        if (queue + 1 < queues.size() && collects(static_cast<std::uint32_t>(queue))) {
            add(Kind::coalescing, queue, 0, 0);
        }
    }
    for (const std::uint32_t queue : plan_.queues) {
        if (active && is_transmit(queue) && queues.at(queue).state == spec::kRun &&
            queues.at(queue).chains.size() + backlog_[queue] < plan_.most_sent) {
            add(Kind::send, queue, 0, 0);
        }
    }
    for (std::size_t change = 0; changes_ < plan_.most_changes && change < plan_.changes.size();
         ++change) {
        if (is_possible(plan_.changes[change])) {
            add(Kind::change, queue_of(plan_.changes[change]), 0, change);
        }
    }
    if (losses_ < plan_.most_losses) {
        for (const std::uint32_t event : {EVENT_QUEUE, EVENT_CTRL, EVENT_TABLE}) {
            if ((armed_ & spec::bit(event)) == 0 && can_lose(event)) {
                add(Kind::lose, 0, 0, event);
            }
        }
    }
    return events;
}

/// The next change of the event is lost, whenever that is. So inside a pass it is enough to
/// decide it right behind each change, and all others are decided before the pass.
bool World::can_lose(std::uint32_t event) const {
    return script_.step == nullptr || script_.every_access || (raised_ & spec::bit(event)) != 0;
}

std::vector<Event> World::events() const {
    std::vector<Event> events = stimuli();
    if (!started_) {
        return events;
    }
    for (std::size_t word = 0; word < words_->size(); ++word) {
        if (words_->runs(word, now_us())) {
            events.push_back({.kind = Kind::deadline, .what = static_cast<std::uint8_t>(word)});
        }
    }
    if (ages_ < plan_.most_ages && !pass_is_due() &&
        std::ranges::any_of(
            std::views::iota(0U, numbers_.queues()),
            [&](std::uint32_t queue) {
                return queue_register(queue, REG_Q_INFLIGHT) != 0 && !is_old(queue);
            })) {
        events.push_back({.kind = Kind::age, .queue = Event::kWholeCard});
    }
    return events;
}

void World::apply(const Event& event, Stimulus& card) {
    openings_.expect_others();
    switch (event.kind) {
        case Kind::frame:
            // A discarded buffer is still there.
            if (backlog_.at(event.queue) == arriving_) {
                guest_.offer_buffer(event.queue);
                ++backlog_[event.queue];
            }
            ++arriving_;
            (void)card.receive(kFrame, card.now_ns(), 0);
            break;
        case Kind::finish: {
            const Follower::Queue& at = follower_.queues().at(event.queue);
            const Follower::Chain& chain = event.place < Event::kFenced
                                               ? at.chains.at(event.place)
                                               : at.fenced.at(event.place - Event::kFenced);
            card.finish_dma(chain.number, static_cast<DmaStep>(event.what));
            break;
        }
        case Kind::coalescing:
            expired_ |= 1U << event.queue;
            card.expire_coalescing(event.queue);
            break;
        case Kind::deadline:
            words_->expire(event.what, now_us());
            card.raise_event(EVENT_TIMER);
            break;
        case Kind::change:
            ++changes_;
            make(plan_.changes.at(event.what), card);
            break;
        case Kind::send:
            guest_.offer_frame(event.queue);
            ++backlog_.at(event.queue);
            card.ring_doorbell(event.queue);
            break;
        case Kind::age:
            ++ages_;
            grow_old();
            follower_.grow_old();
            break;
        case Kind::lose:
            ++losses_;
            armed_ |= spec::bit(event.what);
            card.lose_next(event.what);
            break;
    }
}

void World::make(const HostChange& change, Stimulus& card) {
    switch (change.kind) {
        case HostChange::Kind::command:
            commands_.push_back(static_cast<std::uint8_t>(&change - plan_.changes.data()));
            offer_command(change, card);
            break;
        case HostChange::Kind::reset:
            card.request_reset();
            break;
        case HostChange::Kind::start:
            start_driver(card);
            break;
        case HostChange::Kind::stop:
        case HostChange::Kind::enable:
            card.set_host_enable(change.queue, change.kind == HostChange::Kind::enable);
            break;
    }
}

void World::start_driver(Stimulus& card) {
    guest_.clear();
    forget_rings();
    std::vector<std::uint32_t> used = plan_.queues;
    used.push_back(control_queue());
    for (const std::uint32_t queue : used) {
        card.set_host_enable(queue, false);
        card.set_ring(queue, Guest::ring(queue));
        card.set_host_enable(queue, true);
    }
    card.set_driver_ok(kFeatures);
}

/// Time moves until each operation sticks, but no deadline ends: the firmware arms the timer
/// again and again. So the only difference is the age.
void World::grow_old() {
    const Step* const step = std::exchange(script_.step, nullptr);
    const auto youngest = [&] {
        std::uint32_t age = kOldUs;
        for (std::uint32_t queue = 0; queue < numbers_.queues(); ++queue) {
            if (queue_register(queue, REG_Q_INFLIGHT) != 0) {
                age = std::min(age, queue_register(queue, REG_Q_AGE_US));
            }
        }
        return age;
    };
    while (youngest() < kOldUs) {
        settle_words();
        machine().raise_event(EVENT_TIMER);
        while (pass_is_due()) {
            machine().run_pass();
        }
        const std::uint64_t stride = std::min(kStrideUs, kOldUs - youngest());
        machine().run_until(machine().now_ns() + (stride * 1'000));
    }
    script_.step = step;
}

void World::offer_command(const HostChange& change, Stimulus& card) {
    ++backlog_.at(control_queue());
    guest_.offer_command(control_queue(), change.command);
    rules_.offer_command(change.command, kFeatures);
    card.ring_doorbell(control_queue());
}

// The times

void World::settle_words() {
    if (started_) {
        words_->settle(now_us());
    }
}

bool World::is_old(std::uint32_t queue) const {
    return queue_register(queue, REG_Q_AGE_US) > kStuckUs;
}

std::optional<std::string> World::wrong_times() const {
    if (const auto left = timer_left_us(); left && *left < kTimerMarginUs) {
        return "the timer of the card would end in " + std::to_string(*left) + " us";
    }
    for (std::uint32_t queue = 0; queue < numbers_.queues(); ++queue) {
        const std::uint32_t age = queue_register(queue, REG_Q_AGE_US);
        if (age > kYoungUs && age < kSurelyStuckUs) {
            return "an operation of queue " + std::to_string(queue) + " has nearly stuck";
        }
    }
    return std::nullopt;
}

std::optional<std::uint32_t> World::timer_left_us() const {
    if (machine().peek(REG_TIMER_ON) == 0) {
        return std::nullopt;
    }
    return machine().peek(REG_TIMER_CMP) - now_us();
}

// The key

Key World::key() const { return key_with(0, true); }

Key World::key_with(std::uint64_t extra, bool with_firmware) const {
    Key key{.first = 0x243F6A8885A308D3, .second = 0x13198A2E03707344};
    const auto add = [&](std::uint64_t value) {
        mix(key.first, value);
        key.second = (key.second + value + 1) * 0xD6E8FEB86659FD93;
        key.second ^= key.second >> 32U;
    };
    add(extra);
    add((follower_.waits() ? 1U : 0U) | (started_ ? 2U : 0U));
    for (const std::uint32_t offset :
         {REG_HOST_STATE, REG_EV_PENDING, REG_QUEUE_PENDING, REG_ERR_STICKY, REG_CC_STATE,
          REG_HOST_STATUS, REG_FW_STATE, REG_TIMER_ON, REG_LINK_STATE}) {
        add(machine().peek(offset));
    }
    const std::uint32_t generation = machine().peek(REG_TBL_GEN);
    add(generation - machine().peek(REG_TBL_OLDEST));
    const auto add_chain = [&](const Follower::Chain& chain) {
        std::uint64_t value = generation - chain.generation.value_or(generation);
        for (const Progress progress : chain.steps) {
            value = (value << 2U) | std::to_underlying(progress);
        }
        add(value);
    };
    for (std::uint32_t queue = 0; queue < numbers_.queues(); ++queue) {
        const Follower::Queue& at = follower_.queues()[queue];
        for (const std::uint32_t offset :
             {REG_Q_STATE, REG_Q_HOST, REG_Q_INFLIGHT, REG_Q_ERR, REG_Q_THROTTLED}) {
            add(queue_register(queue, offset));
        }
        add((at.chains.size() << 32U) | (at.fenced.size() << 16U) | at.unreported);
        add((std::uint64_t{backlog_[queue]} << 1U) | (is_old(queue) ? 1U : 0U));
        std::ranges::for_each(at.chains, add_chain);
        std::ranges::for_each(at.fenced, add_chain);
    }
    std::ranges::for_each(rules_.key(), add);
    add((std::uint64_t{changes_} << 48U) | (std::uint64_t{losses_} << 32U) |
        (std::uint64_t{armed_} << 16U) | arriving_);
    add((commands_.size() << 32U) | expired_);
    add(ages_);
    std::ranges::for_each(commands_, add);
    if (!with_firmware || !started_) {
        return key;
    }
    words_->describe(now_us(), machine().peek(REG_CC_SEQ), add);
    return key;
}

checks::StateGraph::Facts World::facts() const {
    std::uint64_t open = pass_is_due() ? kPass : 0;
    for (const Event& event : events()) {
        // An operation may stick for ever if the firmware has to stop the queue anyway.
        const bool sticks = event.kind == Kind::finish &&
                            (is_old(event.queue) || !follower_.queues().at(event.queue).fetches());
        open |= sticks ? 0 : duty(event);
    }
    return {.as_wanted = checks::Invariants::is_as_wanted(machine(), kProfile),
            .command_waits = rules_.command_waits(machine()),
            .open = open};
}

}  // namespace nic::explore
