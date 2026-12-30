#include "host/checks/pass_view.hpp"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <optional>
#include <span>

#include "host/checks/command_view.hpp"
#include "host/checks/device_view.hpp"
#include "host/checks/spec.hpp"
#include "host/checks/sweep.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"

namespace nic::checks {
namespace {

std::optional<std::uint32_t> last_read(std::span<const Access> accesses, std::uint32_t address) {
    std::optional<std::uint32_t> value;
    for (const Access& access : accesses) {
        if (!access.write && access.address == address) {
            value = access.value;
        }
    }
    return value;
}

/// The value of all reads. Two calls or the reset step may read a queue again. Which read
/// then counts as the last service is open if they differ.
std::optional<std::uint32_t> only_read(std::span<const Access> accesses, std::uint32_t address) {
    const auto value = last_read(accesses, address);
    const bool same = std::ranges::none_of(accesses, [&](const Access& access) {
        return !access.write && access.address == address && access.value != value;
    });
    return same ? value : std::nullopt;
}

}  // namespace

std::uint32_t event_to_serve(std::uint32_t pending, std::uint64_t run, std::uint32_t rotated) {
    const auto lowest = static_cast<std::uint32_t>(std::countr_zero(pending));
    if (run % spec::kRotatingEvery != 0) {
        return lowest;
    }
    const std::uint32_t behind = pending & ~((spec::bit(rotated) << 1U) - 1);
    return behind == 0 ? lowest : static_cast<std::uint32_t>(std::countr_zero(behind));
}

void PassView::apply(const Observation& entry, const DeviceView& device,
                     const CommandView& command) {
    command_waits_ = command.waits();
    command_dropped_ = command.dropped();
    reset_done_ |= device.completes_reset(entry);
    completed_ |= device.completes_command(entry);
    switch (entry.kind) {
        case Observed::cpu_start:
            start(entry);
            break;
        case Observed::pass_begin:
            phase_ = Phase::pass;
            accesses_.clear();
            pass_time_.reset();
            served_.reset();
            served_queues_ = 0;
            completed_ = false;
            reset_done_ = false;
            break;
        case Observed::pass_end:
            end_pass(device);
            phase_ = Phase::between;
            break;
        case Observed::wait_begin:
            phase_ = Phase::waiting;
            break;
        case Observed::wait_end:
            phase_ = Phase::between;
            break;
        case Observed::read:
        case Observed::write:
            access(entry, device);
            break;
        default:
            break;
    }
}

void PassView::start(const Observation& entry) {
    phase_ = Phase::start;
    accesses_.clear();
    pass_time_.reset();
    start_time_.reset();
    started_ns_ = entry.time_ns;
    runs_ = 0;
    rotated_ = EVENT_LINK;
    last_idle_ = false;
    served_.reset();
    certain_ = spec::kAllEvents;
    possible_ = spec::kAllEvents;
    last_ = {};
    sweep_requested_ = false;
}

void PassView::access(const Observation& entry, const DeviceView& device) {
    const bool write = entry.kind == Observed::write;
    accesses_.push_back(
        {.address = entry.address, .value = entry.value, .number = entry.number, .write = write});
    if (!write) {
        if (entry.address == spec::reg(REG_TIME_US) && !pass_time_) {
            pass_time_ = entry.value;
            if (phase_ == Phase::start) {
                start_time_ = entry.value;
                sweep_due_ = entry.value + spec::kSweepPeriodUs;
                last_sweep_ = entry.value;
            }
        }
        return;
    }
    if (phase_ != Phase::pass || served_) {
        return;
    }
    if (entry.address == spec::reg(REG_EV_PENDING)) {
        if (const std::uint32_t cleared = entry.value & spec::kClearableEvents; cleared != 0) {
            serve(static_cast<std::uint32_t>(std::countr_zero(cleared)));
        }
    } else if (entry.address == spec::reg(REG_QUEUE_PENDING)) {
        serve(EVENT_QUEUE);
        served_queues_ = entry.value & device.numbers().queue_mask();
    }
}

void PassView::serve(std::uint32_t event) {
    served_ = event;
    clear_index_ = accesses_.size() - 1;
    ++runs_;
    if (runs_ % spec::kRotatingEvery == 0) {
        rotated_ = event;
    }
    certain_ &= ~spec::bit(event);
    possible_ &= ~spec::bit(event);
}

std::span<const Access> PassView::after_clear() const {
    return served_ ? accesses().subspan(clear_index_ + 1) : std::span<const Access>{};
}

Choice PassView::choice() const {
    Choice choice;
    const std::uint32_t open = possible_ & ~certain_;
    for (const Access& access : accesses_) {
        if (access.write || access.address != spec::reg(REG_EV_PENDING)) {
            continue;
        }
        // Every subset of the bits that may be set.
        std::uint32_t subset = open;
        while (true) {
            const std::uint32_t pending = (access.value & spec::kAllEvents) | certain_ | subset;
            if (pending == 0) {
                choice.idle = true;
            } else {
                choice.events |= spec::bit(event_to_serve(pending, runs_ + 1, rotated_));
            }
            if (subset == 0) {
                break;
            }
            subset = (subset - 1) & open;
        }
    }
    return choice;
}

bool PassView::sweeps() const {
    return served_ == EVENT_TIMER &&
           (sweep_requested_ || (pass_time_ && spec::reached(*pass_time_, sweep_due_)));
}

SweepResult PassView::sweep(const DeviceView& device) const {
    LastService expected = last_;
    if (command_waits_) {
        expected.table_idle = 0;
    }
    if (command_dropped_ || reset_done_ || (device.part() >= 1 && device.reset_requested())) {
        // The reset step may wait for the table, or not have come to it. The firmware may not
        // know yet that its command is gone.
        expected.table_idle.reset();
    }
    return judge_sweep(after_clear(), expected, device.numbers().queues());
}

std::optional<std::uint32_t> PassView::next_sweep() const {
    if (!start_time_) {
        return std::nullopt;
    }
    const bool done = phase_ == Phase::pass && served_ == EVENT_TIMER && pass_time_ &&
                      spec::reached(*pass_time_, sweep_due_);
    return done ? sweep_due_ + spec::kSweepPeriodUs : sweep_due_;
}

std::optional<std::uint32_t> PassView::sweep_age() const {
    if (!pass_time_ || !start_time_) {
        return std::nullopt;
    }
    return sweeps() ? 0 : *pass_time_ - last_sweep_;
}

void PassView::set_pending(std::uint32_t certain, std::uint32_t possible) {
    certain_ |= certain;
    possible_ |= certain | possible;
}

void PassView::end_pass(const DeviceView& device) {
    last_idle_ = !served_;
    if (!served_) {
        return;
    }
    if (*served_ == EVENT_TIMER) {
        if (sweeps()) {
            const SweepResult result = sweep(device);
            set_pending(result.certain, result.possible);
            const auto next = next_sweep();
            last_sweep_ = pass_time_.value_or(last_sweep_);
            sweep_due_ = next.value_or(sweep_due_);
            sweep_requested_ = false;
        }
        return;
    }
    remember_levels(device);
    if (completed_) {
        // The slot is empty now. If the command waited for the table, that is over.
        last_.command_state = 0;
        if (served_ == EVENT_TABLE) {
            last_.table_idle = 1;
        }
    }
}

void PassView::remember_levels(const DeviceView& device) {
    const auto handler = after_clear();
    const auto read = [&](std::uint32_t offset) { return last_read(handler, spec::reg(offset)); };
    switch (*served_) {
        case EVENT_FATAL:
            if (std::ranges::any_of(handler, [](const Access& access) {
                    return access.address == spec::reg(REG_ERR_STICKY) && access.value != 0;
                })) {
                sweep_requested_ = true;
                set_pending(spec::bit(EVENT_TIMER), 0);
            }
            break;
        case EVENT_HOST:
            last_.host_state = read(REG_HOST_STATE);
            break;
        case EVENT_QUEUE:
            for (std::uint32_t queue = 0; queue < device.numbers().queues(); ++queue) {
                if ((served_queues_ & (1U << queue)) != 0) {
                    last_.queue_state.at(queue) =
                        only_read(handler, spec::queue_reg(queue, REG_Q_STATE));
                    last_.queue_host.at(queue) =
                        only_read(handler, spec::queue_reg(queue, REG_Q_HOST));
                } else if (const auto again =
                               last_read(handler, spec::queue_reg(queue, REG_Q_STATE));
                           again && again != last_.queue_state.at(queue)) {
                    // The reset step has read it. That need not count as a service.
                    last_.queue_state.at(queue).reset();
                }
            }
            break;
        case EVENT_CTRL:
            last_.command_state = read(REG_CC_STATE);
            last_.command_number = read(REG_CC_SEQ);
            break;
        case EVENT_TABLE: {
            const auto oldest = read(REG_TBL_OLDEST);
            const auto newest = read(REG_TBL_GEN);
            last_.table_idle.reset();
            if (oldest && newest) {
                last_.table_idle = *oldest == *newest ? 1U : 0U;
            }
            break;
        }
        case EVENT_MBOX:
            last_.mailbox_state = read(REG_MB_STATE);
            break;
        case EVENT_LINK:
            last_.link_state = read(REG_LINK_STATE);
            last_.link_rate = read(REG_LINK_RATE);
            break;
        default:
            break;
    }
    // Later stages empty a slot or change the table in the same pass. Then the
    // firmware expects the new level. In a stage without these parts it is unknown.
    for (const Access& access : handler) {
        if (!access.write) {
            continue;
        }
        if (access.address == spec::reg(REG_MB_DONE)) {
            last_.mailbox_state.reset();
        } else if (device.stage() >= 2) {
            continue;
        } else if (access.address == spec::reg(REG_CC_DONE)) {
            last_.command_state.reset();
            last_.command_number.reset();
        } else if (access.address == spec::reg(REG_TBL_CTL)) {
            last_.table_idle.reset();
        }
    }
}

}  // namespace nic::checks
