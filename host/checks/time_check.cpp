#include "host/checks/time_check.hpp"

#include <algorithm>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "host/checks/check.hpp"
#include "host/checks/device_view.hpp"
#include "host/checks/pass_view.hpp"
#include "host/checks/reconciler_view.hpp"
#include "host/checks/ring_view.hpp"
#include "host/checks/spec.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"

namespace nic::checks {

void TimeCheck::observe(const Observation& entry, const Timeline& before) {
    const PassView& cpu = before.cpu;
    check_start(entry, cpu);
    if (!before.device.identity_matches()) {
        // The firmware only feeds, and LOP-06 does not apply.
        return;
    }
    check_lost(entry, before);
    if (before.stage >= 2) {
        check_command(entry, before);
    }
    if (before.part >= 2) {
        follow_queues(entry, before);
        follow_stuck_command(entry, before);
        if (entry.kind == Observed::pass_end || entry.kind == Observed::closed) {
            check_bounds(entry, before);
            check_stuck_queues(entry, before);
        }
    }
    switch (entry.kind) {
        case Observed::cpu_start:
            fed_ = false;
            set_timer_ = false;
            timer_fired_ = false;
            break;
        case Observed::pass_begin:
            if (cpu.phase() == Phase::start) {
                sampled();
                check_timer(entry, before, "sweep timer after the start sequence");
            }
            fed_ = false;
            set_timer_ = false;
            timer_fired_ = false;
            break;
        case Observed::read:
        case Observed::write:
            check_feed(entry, cpu);
            break;
        case Observed::level:
            timer_fired_ |= entry.address == spec::reg(REG_TIMER_ON);
            break;
        case Observed::pass_end:
            check_pass_end(entry, before);
            break;
        default:
            break;
    }
}

/// A lost event is served within 15 ms, a lost TIMER event excepted.
void TimeCheck::check_lost(const Observation& entry, const Timeline& before) {
    if (entry.kind == Observed::cpu_start) {
        // Every deadline starts again.
        lost_ns_ = {};
        waiting_ = 0;
        return;
    }
    if (entry.kind == Observed::write) {
        last_write_ = entry;
    }
    if (waiting_ != 0) {
        check_limit(entry);
        if (entry.kind == Observed::write && before.cpu.phase() == Phase::pass &&
            !before.cpu.served()) {
            note_service(entry);
        }
    }
    if (const auto lost = lost_ns_.at(EVENT_TABLE); lost && entry.time_ns > *lost &&
                                                    before.command.counts_on_command() &&
                                                    !before.device.table_is_idle()) {
        // What the lost event told is what the command waits for the end of.
        lost_ns_.at(EVENT_TABLE).reset();
        --waiting_;
    }
    if (entry.kind == Observed::lost) {
        note_loss(entry, before);
    }
}

/// CCX-04, and 15 ms if an event was lost. A command that changes settings has all the
/// time that a frame holds an old generation.
void TimeCheck::check_command(const Observation& entry, const Timeline& before) {
    if (!before.device.table_is_idle()) {
        table_idle_ns_.reset();
    } else if (!table_idle_ns_) {
        table_idle_ns_ = now_ns_;
    }
    now_ns_ = entry.time_ns;
    if (entry.kind == Observed::cpu_start) {
        command_loss_ns_.reset();
    } else if (entry.kind == Observed::lost &&
               (entry.value & (spec::bit(EVENT_CTRL) | spec::bit(EVENT_TABLE))) != 0) {
        command_loss_ns_ = entry.time_ns;
    }
    const auto& command = before.host.command();
    const auto& pending = before.host.model().pending();
    if (!command || !pending || entry.kind == Observed::cpu_start) {
        return;
    }
    // The entry of the loss may come before the one that shows the command.
    const bool lost_event = command_loss_ns_ && *command_loss_ns_ >= command->posted_ns;
    const bool waits_for_table = pending->verdict.ok();
    if ((waits_for_table && !table_idle_ns_) || (lost_event && !limit_lost_events_)) {
        return;
    }
    const std::uint64_t limit = lost_event ? spec::kLostEventLimitNs : spec::kCommandLimitNs;
    const std::uint64_t due =
        std::max({command->posted_ns, before.cpu.started_ns(),
                  waits_for_table ? table_idle_ns_.value_or(0) : std::uint64_t{0}}) +
        limit;
    if (before.device.completes_command(entry)) {
        sampled();
    }
    if (entry.time_ns > due) {
        fail(entry, "CCX-04", "CC_DONE for the command in the slot", std::format("by {} ns", due),
             "not written");
    }
}

std::uint64_t TimeCheck::due(std::uint64_t start_ns, std::uint64_t limit_ns) const {
    // A loss may be recorded ahead of the change that starts the time.
    const auto losses = std::ranges::count_if(
        losses_ns_, [&](std::uint64_t time_ns) { return time_ns >= start_ns; });
    return start_ns + limit_ns + (static_cast<std::uint64_t>(losses) * spec::kLostEventLimitNs);
}

/// The host switches a queue that runs, or asks for a reset.
void TimeCheck::follow_wishes(const Observation& entry, const DeviceView& device) {
    const auto told = spec::queue_register(entry.address, device.numbers().queues());
    const std::uint32_t state = told ? device.queue_state(told->queue) : spec::kDisabled;
    if (told && told->offset == REG_Q_HOST && (state == spec::kRun || state == spec::kError)) {
        stops_ns_.at(told->queue) =
            (entry.value & 1U) == 0 ? std::optional{entry.time_ns} : std::nullopt;
    } else if (entry.address == spec::reg(REG_HOST_STATE) &&
               (entry.value & spec::kResetRequest) != 0 && !reset_ns_) {
        reset_ns_ = entry.time_ns;
    }
}

/// Since when each queue and the reset have their time.
void TimeCheck::follow_queues(const Observation& entry, const Timeline& before) {
    const DeviceView& device = before.device;
    if (entry.kind == Observed::cpu_start) {
        // Every deadline starts again.
        for (auto& stop : stops_ns_) {
            stop = stop ? std::optional{entry.time_ns} : stop;
        }
        reset_ns_ = reset_ns_ ? std::optional{entry.time_ns} : reset_ns_;
        command_ns_ = command_ns_ ? std::optional{entry.time_ns} : command_ns_;
        losses_ns_.clear();
        return;
    }
    if (entry.kind == Observed::lost) {
        losses_ns_.push_back(entry.time_ns);
        return;
    }
    if (entry.kind == Observed::level) {
        follow_wishes(entry, device);
        return;
    }
    if (device.completes_reset(entry)) {
        if (const std::uint64_t limit = due(reset_ns_.value_or(entry.time_ns), spec::kResetLimitNs);
            entry.time_ns > limit) {
            fail(entry, "RST-05", "RESET_DONE", std::format("by {} ns", limit), "later");
        }
        sampled();
        reset_ns_.reset();
    }
    const auto taken = device.accepted(entry);
    if (!taken) {
        return;
    }
    auto& stop = stops_ns_.at(taken->queue);
    if (taken->command == spec::kStopQueue || taken->command == spec::kAbortQueue) {
        if (device.queue_state(taken->queue) == spec::kStopping && !device.reset_requested()) {
            ++deadlines_;
            sampled();
        }
        stop = stop.value_or(entry.time_ns);
    } else if (taken->command == spec::kForceQueue) {
        ++deadlines_;
        sampled();
    }
}

/// CCX-05: the time from the slot to the status byte, over every recovery between them.
void TimeCheck::follow_stuck_command(const Observation& entry, const Timeline& before) {
    const DeviceView& device = before.device;
    const std::uint32_t control = device.numbers().queues() - 1;
    if (entry.kind == Observed::level && (entry.value & 1U) != 0 &&
        entry.address == spec::queue_reg(control, REG_Q_HOST)) {
        control_on_ns_ = entry.time_ns;
    }
    if (const auto& command = before.host.command(); command && !command_ns_) {
        // While the host keeps the queue off, no recovery starts it again.
        command_ns_ = std::max(command->posted_ns, control_on_ns_);
        control_stops_ = 0;
        other_stops_ = 0;
    }
    if (!command_ns_) {
        return;
    }
    const bool shown =
        (entry.kind == Observed::dma_end && entry.address == control &&
         entry.value == std::to_underlying(DmaStep::status)) ||
        // A command that the test has put into the slot has no chain.
        (device.completes_command(entry) && before.rings.queues().at(control).chains.empty());
    // Behind a bad ring the queue stays in ERROR until the host acts (QRC-02), and the next
    // chain waits for that too.
    const bool given_up = device.reset_requested() || !device.host_enabled(control) ||
                          device.queue_state(control) == spec::kError;
    const bool held = before.host.holds_old_generation();
    if (const auto taken = device.accepted(entry); taken && taken->command == spec::kStopQueue) {
        ++(taken->queue == control ? control_stops_ : other_stops_);
    }
    if (held) {
        command_ns_ = entry.time_ns;
    }
    // One stuck operation is part of the first bound.
    const std::uint32_t stops = control_stops_ + (other_stops_ != 0 ? 1U : 0U);
    const std::uint32_t further = stops == 0 ? 0 : stops - 1;
    const std::uint64_t limit =
        due(*command_ns_, spec::kStuckCommandLimitNs + (further * spec::kFurtherStuckLimitNs));
    if (!given_up && entry.time_ns > limit) {
        fail(entry, "CCX-05", "status byte of the command", std::format("by {} ns", limit),
             "not visible");
    }
    if (shown || given_up) {
        command_ns_.reset();
    }
}

void TimeCheck::check_bounds(const Observation& entry, const Timeline& before) {
    for (std::uint32_t queue = 0; queue < before.device.numbers().queues(); ++queue) {
        auto& stop = stops_ns_.at(queue);
        if (!stop) {
            continue;
        }
        const RingView::Queue& at = before.rings.queues().at(queue);
        const std::uint32_t state = before.device.queue_state(queue);
        const bool leaves =
            state == spec::kStopping || state == spec::kAborting ||
            ((state == spec::kRun || state == spec::kError) && !before.device.host_enabled(queue));
        const std::uint64_t limit = due(*stop, spec::kStopLimitNs);
        const std::uint64_t end = leaves ? entry.time_ns : at.halted_ns.value_or(*stop);
        if (end > limit) {
            fail(entry, "QRC-03", std::format("HALTED of queue {}", queue),
                 std::format("by {} ns", limit), leaves ? "not yet" : "later");
        }
        if (!leaves) {
            sampled();
            stop.reset();
        }
    }
    const bool held = before.host.holds_old_generation();
    if (reset_ns_ && held) {
        reset_ns_ = entry.time_ns;
    }
    if (const std::uint64_t limit = due(reset_ns_.value_or(entry.time_ns), spec::kResetLimitNs);
        entry.time_ns > limit) {
        fail(entry, "RST-05", "RESET_DONE", std::format("by {} ns", limit), "not written");
    }
}

/// HLT-01: a sweep finds the stuck operation of a queue in RUN or ERROR.
void TimeCheck::check_stuck_queues(const Observation& entry, const Timeline& before) {
    if (before.device.reset_requested()) {
        return;
    }
    for (const std::uint32_t queue : spec::SetBits{before.rings.busy()}) {
        const std::uint32_t state = before.device.queue_state(queue);
        const auto begin = before.rings.oldest_begin_ns(queue);
        if (!begin || (state != spec::kRun && state != spec::kError)) {
            continue;
        }
        const std::uint64_t limit =
            due(std::max(*begin, before.cpu.started_ns()), spec::kStuckLimitNs);
        if (entry.time_ns > limit) {
            fail(entry, "HLT-01", std::format("recovery of queue {}", queue),
                 std::format("STOP by {} ns", limit), "none");
        }
    }
}

void TimeCheck::check_limit(const Observation& entry) {
    for (std::uint32_t event = 0; event < EVENT_COUNT; ++event) {
        const auto lost = lost_ns_.at(event);
        if (limit_lost_events_ && lost && entry.time_ns > *lost + spec::kLostEventLimitNs) {
            fail(entry, "LOP-05",
                 std::format("service of the lost event {}", event_names(spec::bit(event))),
                 std::format("within 15 ms, by {} ns", *lost + spec::kLostEventLimitNs),
                 "not served");
        }
    }
}

void TimeCheck::note_loss(const Observation& entry, const Timeline& before) {
    std::uint32_t bits = entry.address == spec::reg(REG_QUEUE_PENDING)
                             ? spec::bit(EVENT_QUEUE)
                             : entry.value & ~spec::bit(EVENT_TIMER);
    // A write that empties the slot or ERR_STICKY leaves nothing to do.
    if (last_write_.time_ns == entry.time_ns && before.stage >= 2) {
        if (last_write_.address == spec::reg(REG_CC_DONE) && !before.host.command()) {
            bits &= ~spec::bit(EVENT_CTRL);
        }
        if (last_write_.address == spec::reg(REG_ERR_STICKY) &&
            before.device.value(last_write_.address, entry.time_ns) == 0) {
            bits &= ~spec::bit(EVENT_FATAL);
        }
    }
    for (std::uint32_t event = 0; event < EVENT_COUNT; ++event) {
        if ((bits & spec::bit(event)) != 0 && !lost_ns_.at(event)) {
            lost_ns_.at(event) = entry.time_ns;
            ++waiting_;
        }
    }
}

void TimeCheck::note_service(const Observation& entry) {
    std::uint32_t served = 0;
    if (entry.address == spec::reg(REG_QUEUE_PENDING)) {
        served = spec::bit(EVENT_QUEUE);
    } else if (entry.address == spec::reg(REG_EV_PENDING)) {
        served = entry.value & spec::kClearableEvents;
    }
    for (std::uint32_t event = 0; event < EVENT_COUNT; ++event) {
        const auto lost = lost_ns_.at(event);
        if (lost && (served & spec::bit(event)) != 0) {
            sampled();
            longest_loss_ns_ = std::max(longest_loss_ns_, entry.time_ns - *lost);
            lost_ns_.at(event).reset();
            --waiting_;
        }
    }
}

void TimeCheck::check_start(const Observation& entry, const PassView& cpu) {
    if (entry.kind == Observed::cpu_start) {
        ready_ = false;
        return;
    }
    if (ready_ || cpu.phase() != Phase::start) {
        return;
    }
    const std::uint64_t limit = cpu.started_ns() + spec::kStartLimitNs;
    if (entry.time_ns > limit || entry.kind == Observed::pass_begin) {
        fail(entry, "STA-02", "FW_STATE is 1 or 2",
             std::format("within the start sequence and by {} ns", limit), "not written");
    }
    if (entry.kind == Observed::write && entry.address == spec::reg(REG_FW_STATE) &&
        (entry.value == spec::kReady || entry.value == spec::kFailed)) {
        sampled();
        ready_ = true;
    }
}

void TimeCheck::check_feed(const Observation& entry, const PassView& cpu) {
    if (entry.kind == Observed::write &&
        (entry.address == spec::reg(REG_TIMER_CMP) || entry.address == spec::reg(REG_TIMER_ON))) {
        set_timer_ = true;
        timer_fired_ = false;
    }
    const bool feeds = entry.kind == Observed::write && entry.address == spec::reg(REG_WDOG_FEED);
    if (cpu.phase() != Phase::pass) {
        if (feeds) {
            fail(entry, "LOP-06", "feed", "at the end of a pass", "in the start sequence");
        }
        return;
    }
    if (fed_) {
        fail(entry, "LOP-06", "last access of the pass", "the feed",
             std::format("another access, {}", hex(entry.address)));
    }
    if (!feeds) {
        return;
    }
    sampled();
    fed_ = true;
    const auto age = cpu.sweep_age();
    if (!age) {
        fail(entry, "LOP-06", "TIME_US before the feed", "read", "not read");
    } else if (*age >= spec::kSweepAgeLimitUs) {
        fail(entry, "LOP-06", "feed", "none from a sweep age of 50000 us on",
             std::format("fed at an age of {} us", *age));
    }
}

void TimeCheck::check_pass_end(const Observation& entry, const Timeline& before) {
    const PassView& cpu = before.cpu;
    if (cpu.phase() != Phase::pass) {
        return;
    }
    if (const auto age = cpu.sweep_age(); !fed_ && (!age || *age < spec::kSweepAgeLimitUs)) {
        fail(entry, "LOP-06", "feed at the end of the pass",
             age ? std::format("fed, because the sweep age is {} us", *age)
                 : std::string{"TIME_US is read and decides"},
             "not fed");
    }
    if (cpu.served() == EVENT_TIMER) {
        sampled();
        check_timer(entry, before, "sweep timer after a TIMER pass");
    } else if (set_timer_) {
        check_timer(entry, before, "sweep timer after a pass that set it");
    }
}

/// The timer is armed for the next sweep or something earlier, or it has just fired,
/// so that another TIMER pass follows.
void TimeCheck::check_timer(const Observation& entry, const Timeline& before,
                            std::string_view where) {
    auto due = before.cpu.next_sweep();
    if (!due) {
        fail(entry, "LOP-05", where, "TIME_US is read in the start sequence", "not read");
        return;
    }
    // Only a TIMER pass has to look at the deadlines.
    if (const auto deadline = before.reconciler.earliest_deadline();
        deadline && before.part >= 2 && before.cpu.served() == EVENT_TIMER &&
        !spec::reached(*deadline, *due)) {
        due = *deadline + spec::kDeadlineToleranceUs;
    }
    if (set_timer_ && timer_fired_) {
        return;
    }
    const std::uint32_t compare = before.device.timer_compare();
    if (!before.device.timer_armed()) {
        fail(entry, "LOP-05", where, std::format("armed for {} us at the latest", *due),
             "not armed");
    } else if (!spec::reached(*due, compare)) {
        fail(entry, "LOP-05", where, std::format("armed for {} us at the latest", *due),
             std::format("armed for {} us", compare));
    }
}

}  // namespace nic::checks
