#include "host/random/tests/stand_in_reconciler.hpp"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <utility>

#include "host/checks/spec.hpp"
#include "host/random/tests/stand_in.hpp"
#include "host/reference/ring.hpp"
#include "interface/registers.h"

namespace nic::random {
namespace {

namespace spec = checks::spec;

constexpr std::uint32_t kNone = 0;
constexpr std::uint32_t kStuckUs = 20'000;
constexpr std::uint32_t kFloorDivisor = 1'024;

}  // namespace

std::uint32_t StandInReconciler::get(std::uint32_t queue, std::uint32_t offset) {
    return card_->read(spec::queue_reg(queue, offset));
}

void StandInReconciler::set(std::uint32_t queue, std::uint32_t offset, std::uint32_t value) {
    card_->write(spec::queue_reg(queue, offset), value);
}

void StandInReconciler::begin_pass(std::uint32_t time_us) {
    time_us_ = time_us;
    host_state_.reset();
    link_rate_.reset();
}

std::uint32_t StandInReconciler::host_state() {
    if (!host_state_) {
        host_state_ = card_->read(spec::reg(REG_HOST_STATE));
    }
    return *host_state_;
}

void StandInReconciler::call(std::uint32_t queues, bool serves) {
    memory_->recovering &= ~queues;
    (void)host_state();
    for (const std::uint32_t queue : spec::SetBits{queues}) {
        reconcile(queue);
        if (serves) {
            memory_->queues.at(queue).served_state = memory_->queues.at(queue).state;
            memory_->queues.at(queue).served_host = memory_->queues.at(queue).host;
        }
    }
    reset_step();
}

void StandInReconciler::reconcile(std::uint32_t queue) {
    Queue& at = memory_->queues.at(queue);
    std::uint32_t command = spec::kForceQueue;
    // QRC-06: once more behind FORCE.
    for (int calls = 0; calls < 2 && command == spec::kForceQueue; ++calls) {
        at.state = get(queue, REG_Q_STATE);
        at.host = get(queue, REG_Q_HOST);
        if (at.state == spec::kHalted) {
            at.recovers = 0;
        }
        const bool ends = at.state == spec::kStopping || at.state == spec::kAborting;
        if (const std::uint32_t visit = ends ? at.state : 0; at.visit != visit) {
            at.visit = visit;
            at.due_us = ends ? time_us_ + spec::kDeadlineUs : 0;
        }
        const bool wanted = at.host != 0 && host_state() == spec::kDriverOk && at.recovers == 0;
        command = choose(queue, wanted);
        if (command == kNone) {
            return;
        }
        if (command == spec::kStartQueue || command == spec::kResumeQueue) {
            prepare(queue);
        }
        set(queue, REG_Q_CMD, command);
        trace_(spec::kTraceQueueCommand, command, queue);
    }
}

/// The table of the reconciler.
std::uint32_t StandInReconciler::choose(std::uint32_t queue, bool wanted) {
    const Queue& at = memory_->queues.at(queue);
    const bool reset = (host_state() & spec::kResetRequest) != 0;
    const bool over = spec::reached(time_us_, at.due_us);
    switch (at.state) {
        case spec::kDisabled:
            return wanted ? spec::kStartQueue : kNone;
        case spec::kRun:
            if (reset) {
                return spec::kAbortQueue;
            }
            return wanted || flaw_ == Flaw::forgotten_stop ? kNone : spec::kStopQueue;
        case spec::kStopping:
            return reset || over ? spec::kAbortQueue : kNone;
        case spec::kAborting:
            return over && flaw_ != Flaw::no_force ? spec::kForceQueue : kNone;
        case spec::kHalted:
            if (reset) {
                return spec::kReleaseQueue;
            }
            return wanted ? spec::kResumeQueue : kNone;
        case spec::kError:
            if (reset) {
                return spec::kAbortQueue;
            }
            return wanted ? kNone : spec::kStopQueue;
        default:
            return kNone;
    }
}

/// QRC-04, and what START and RESUME have to know.
void StandInReconciler::prepare(std::uint32_t queue) {
    if (!link_rate_) {
        (void)card_->read(spec::reg(REG_FEAT_DRIVER_LOW));
        (void)card_->read(spec::reg(REG_FEAT_DRIVER_HIGH));
        link_rate_ = card_->read(spec::reg(REG_LINK_RATE));
    }
    if (reference::direction_of(queue, numbers_.pairs) == reference::Direction::transmit) {
        set(queue, REG_Q_RATE, *link_rate_ / kFloorDivisor);
        set(queue, REG_Q_BURST, spec::kStartBurst);
    }
}

void StandInReconciler::reset_step() {
    memory_->waits_for_table = 0;
    table_idle_.reset();
    if ((host_state() & spec::kResetRequest) == 0) {
        return;
    }
    for (std::uint32_t queue = 0; queue < numbers_.queues(); ++queue) {
        if (get(queue, REG_Q_STATE) != spec::kDisabled) {
            return;
        }
    }
    const auto idle = [&] {
        const std::uint32_t oldest = card_->read(spec::reg(REG_TBL_OLDEST));
        table_idle_ = oldest == card_->read(spec::reg(REG_TBL_GEN));
        return *table_idle_;
    };
    memory_->waits_for_table = 1;
    if (!idle()) {
        return;
    }
    if (memory_->defaults == 0) {
        for (const std::uint32_t step : {1U, 3U, 2U}) {
            if (flaw_ != Flaw::kept_settings || step != 3) {
                card_->write(spec::reg(REG_TBL_CTL), step);
            }
        }
        memory_->defaults = 1;
        if (!idle()) {
            return;
        }
    }
    card_->write(spec::reg(REG_RESET_DONE), 1);
    trace_(spec::kTraceResetDone, 0, spec::kNoQueue);
    memory_->defaults = 0;
    memory_->waits_for_table = 0;
}

bool StandInReconciler::sweep() {
    std::uint32_t differ = 0;
    const bool reset = (host_state() & spec::kResetRequest) != 0;
    for (std::uint32_t queue = 0; queue < numbers_.queues(); ++queue) {
        Queue& at = memory_->queues.at(queue);
        const std::uint32_t state = get(queue, REG_Q_STATE);
        const std::uint32_t host = get(queue, REG_Q_HOST);
        differ |= state != at.served_state || host != at.served_host ? 1U << queue : 0U;
        if (!reset && (state == spec::kRun || state == spec::kError) &&
            get(queue, REG_Q_AGE_US) > kStuckUs) {
            at.recovers = 1;
            memory_->recovering |= 1U << queue;
        }
    }
    const std::uint32_t pending = card_->read(spec::reg(REG_QUEUE_PENDING));
    return (differ & ~pending) != 0;
}

std::uint32_t StandInReconciler::due_queues() const {
    std::uint32_t due = memory_->recovering;
    for (std::uint32_t queue = 0; queue < numbers_.queues(); ++queue) {
        const Queue& at = memory_->queues.at(queue);
        const bool waits = at.visit != 0;
        due |= waits && spec::reached(time_us_, at.due_us) ? 1U << queue : 0U;
    }
    return due;
}

std::optional<std::uint32_t> StandInReconciler::deadline() const {
    std::optional<std::uint32_t> first;
    for (std::uint32_t queue = 0; queue < numbers_.queues(); ++queue) {
        const Queue& at = memory_->queues.at(queue);
        const bool waits = at.visit != 0;
        if (waits && !spec::reached(time_us_, at.due_us) &&
            (!first || at.due_us - time_us_ < *first - time_us_)) {
            first = at.due_us;
        }
    }
    return first;
}

}  // namespace nic::random
