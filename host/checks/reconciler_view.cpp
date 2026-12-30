#include "host/checks/reconciler_view.hpp"

#include <cstdint>
#include <initializer_list>
#include <optional>

#include "host/checks/device_view.hpp"
#include "host/checks/limits.hpp"
#include "host/checks/pass_view.hpp"
#include "host/checks/spec.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"

namespace nic::checks {
namespace {

constexpr ReconcilerView::Answer kNone = 1;

/// Every state from DISABLED to ERROR.
constexpr std::initializer_list<std::uint32_t> kStates = {
    spec::kDisabled, spec::kRun, spec::kStopping, spec::kAborting, spec::kHalted, spec::kError};

}  // namespace

bool ReconcilerView::is_over(const Start& start, std::uint32_t now) {
    const auto deadline = start.deadline();
    return deadline && spec::reached(now, *deadline);
}

void ReconcilerView::apply(const Observation& entry, const DeviceView& device,
                           const PassView& cpu) {
    if (const auto time = untimed_ ? cpu.pass_time() : std::nullopt; time && cpu.in_handler()) {
        note_time(*time);
    }
    if (entry.kind == Observed::cpu_start || entry.kind == Observed::pass_begin) {
        calls_ = {};
        host_state_.reset();
        may_be_due_ = 0;
        due_ = 0;
        found_due_ = false;
        if (entry.kind == Observed::cpu_start) {
            visits_ = {};
            recovering_ = {};
        }
        return;
    }
    if (!cpu.in_handler()) {
        return;
    }
    if (cpu.served() == EVENT_TIMER && !found_due_ && cpu.pass_time()) {
        find_due(cpu);
    }
    if (entry.kind == Observed::read) {
        read(entry, device, cpu);
        return;
    }
    const auto written = spec::queue_register(entry.address, device.numbers().queues());
    if (entry.kind == Observed::write && written && written->offset == REG_Q_CMD) {
        Call& call = calls_.at(written->queue);
        call.command = entry.value;
        call.over = entry.value != spec::kForceQueue;
        call.state.reset();
        if (auto& visit = visits_.at(written->queue); visit) {
            visit->commanded = true;
        }
        if (!call.over) {
            may_be_due_ |= 1U << written->queue;
        }
    }
}

void ReconcilerView::find_due(const PassView& cpu) {
    found_due_ = true;
    for (std::uint32_t queue = 0; queue < kMaxQueues; ++queue) {
        const auto& visit = visits_.at(queue);
        if (!visit) {
            continue;
        }
        const std::uint32_t now = cpu.pass_time().value_or(0);
        may_be_due_ |= is_over(visit->first, now + spec::kDeadlineToleranceUs) ? 1U << queue : 0U;
        due_ |= !visit->commanded && is_over(visit->certain, now - spec::kDeadlineToleranceUs)
                    ? 1U << queue
                    : 0U;
    }
}

void ReconcilerView::read(const Observation& entry, const DeviceView& device, const PassView& cpu) {
    if (entry.address == spec::reg(REG_HOST_STATE)) {
        host_state_ = entry.value;
        for (Call& call : calls_) {
            call.outdated = call.state.has_value();
        }
        return;
    }
    const auto found = spec::queue_register(entry.address, device.numbers().queues());
    if (!found) {
        return;
    }
    Call& call = calls_.at(found->queue);
    if (found->offset == REG_Q_AGE_US) {
        const bool runs = call.state == spec::kRun || call.state == spec::kError;
        const bool reset = (host_state_.value_or(0) & spec::kResetRequest) != 0;
        if (device.part() >= 2 && cpu.sweeps() && runs && !reset &&
            entry.value > spec::kDeadlineUs) {
            recovering_.at(found->queue) = true;
            may_be_due_ |= 1U << found->queue;
            due_ |= 1U << found->queue;
        }
        return;
    }
    if (call.over) {
        return;
    }
    if (found->offset == REG_Q_HOST) {
        call.host = entry.value;
    }
    // A sweep reads the states before the calls. Behind the calls the reset step reads them
    // once more.
    if (found->offset != REG_Q_STATE || (cpu.served() != EVENT_TIMER && call.state)) {
        return;
    }
    call.state = entry.value;
    call.host_state = host_state_;
    call.outdated = false;
    if ((callable(cpu, device.numbers().queue_mask()) & (1U << found->queue)) != 0) {
        note_state(found->queue, entry.value, cpu);
    }
}

void ReconcilerView::note_state(std::uint32_t queue, std::uint32_t state, const PassView& cpu) {
    auto& visit = visits_.at(queue);
    if (state != spec::kStopping && state != spec::kAborting) {
        if (visit && cpu.served() == EVENT_TIMER && (due_ & (1U << queue)) == 0) {
            // It may have been the read of the sweep. Then the deadline still leads to a call.
            visit->commanded = true;
        } else {
            visit.reset();
        }
        recovering_.at(queue) = recovering_.at(queue) && state != spec::kHalted;
        return;
    }
    if (!visit || visit->state != state || visit->commanded) {
        visit = Visit{.state = state, .first = {}, .certain = {}, .commanded = false};
    }
    untimed_ = true;
    visit->first.begun = true;
    visit->certain.begun |= cpu.served() != EVENT_TIMER || (due_ & (1U << queue)) != 0;
    if (const auto time = cpu.pass_time()) {
        note_time(*time);
    }
}

void ReconcilerView::note_time(std::uint32_t pass_time) {
    untimed_ = false;
    for (auto& visit : visits_) {
        for (Start* start : {visit ? &visit->first : nullptr, visit ? &visit->certain : nullptr}) {
            if (start != nullptr && start->begun && !start->time_us) {
                start->time_us = pass_time;
            }
        }
    }
}

std::uint32_t ReconcilerView::callable(const PassView& cpu, std::uint32_t all) const {
    switch (cpu.served().value_or(EVENT_COUNT)) {
        case EVENT_QUEUE:
            return cpu.served_queues();
        case EVENT_HOST:
            return all;
        case EVENT_TIMER:
            return may_be_due_;
        default:
            return 0;
    }
}

std::uint32_t ReconcilerView::required(const PassView& cpu, std::uint32_t all) const {
    std::uint32_t forced = 0;
    for (std::uint32_t queue = 0; queue < kMaxQueues; ++queue) {
        forced |= calls_.at(queue).command == spec::kForceQueue ? 1U << queue : 0U;
    }
    return cpu.served() == EVENT_TIMER ? due_ | forced : callable(cpu, all);
}

ReconcilerView::Answer ReconcilerView::after_deadline(std::uint32_t queue, std::uint32_t state,
                                                      std::uint32_t command,
                                                      const PassView& cpu) const {
    const auto& visit = visits_.at(queue);
    const auto now = cpu.pass_time();
    if (!visit || visit->state != state || visit->commanded || !now ||
        !is_over(visit->first, *now + spec::kDeadlineToleranceUs)) {
        return kNone;
    }
    const Answer given = 1U << command;
    return is_over(visit->certain, *now - spec::kDeadlineToleranceUs) ? given : given | kNone;
}

ReconcilerView::Answer ReconcilerView::answer(std::uint32_t queue, std::uint32_t host_state,
                                              std::uint32_t state, bool enabled,
                                              const DeviceView& device, const PassView& cpu) const {
    const bool reset = (host_state & spec::kResetRequest) != 0;
    const bool wanted = enabled && host_state == spec::kDriverOk &&
                        may_negotiate(device.features()) && !recovering_.at(queue);
    if (device.part() < 2 && state != spec::kDisabled) {
        return kNone;
    }
    switch (state) {
        case spec::kDisabled:
            return wanted ? 1U << spec::kStartQueue : kNone;
        case spec::kRun:
        case spec::kError:
            if (reset) {
                return 1U << spec::kAbortQueue;
            }
            return wanted ? kNone : 1U << spec::kStopQueue;
        case spec::kStopping:
            return reset ? 1U << spec::kAbortQueue
                         : after_deadline(queue, state, spec::kAbortQueue, cpu);
        case spec::kAborting:
            return after_deadline(queue, state, spec::kForceQueue, cpu);
        case spec::kHalted:
            if (reset) {
                return 1U << spec::kReleaseQueue;
            }
            return wanted ? 1U << spec::kResumeQueue : kNone;
        default:
            return kNone;
    }
}

ReconcilerView::Answer ReconcilerView::answer(std::uint32_t queue, const DeviceView& device,
                                              const PassView& cpu) const {
    const Call& call = calls_.at(queue);
    Answer all = 0;
    for (const std::uint32_t state : kStates) {
        for (const std::uint32_t host_state : {0U, spec::kResetRequest, spec::kDriverOk}) {
            for (const std::uint32_t host : {0U, 1U}) {
                if (call.state.value_or(state) == state &&
                    call.host_state.value_or(host_state) == host_state &&
                    (call.host.value_or(host) & 1U) == host) {
                    all |= answer(queue, host_state, state, host != 0, device, cpu);
                }
            }
        }
    }
    return all;
}

std::optional<std::uint32_t> ReconcilerView::earliest_deadline() const {
    std::optional<std::uint32_t> earliest;
    for (const auto& visit : visits_) {
        if (const auto deadline =
                visit && !visit->commanded ? visit->certain.deadline() : std::nullopt) {
            earliest = earliest && spec::reached(*deadline, *earliest) ? earliest : deadline;
        }
    }
    return earliest;
}

}  // namespace nic::checks
