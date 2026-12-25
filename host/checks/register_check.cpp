#include "host/checks/register_check.hpp"

#include <algorithm>
#include <cstdint>
#include <format>
#include <optional>
#include <string>

#include "host/checks/check.hpp"
#include "host/checks/device_view.hpp"
#include "host/checks/limits.hpp"
#include "host/checks/pass_view.hpp"
#include "host/checks/spec.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"

namespace nic::checks {
namespace {

bool is_access(Observed kind) { return kind == Observed::read || kind == Observed::write; }

/// An entry of the device side, which may belong to the same instant as the last one.
bool is_device_side(Observed kind) {
    return kind == Observed::level || kind == Observed::pending || kind == Observed::lost;
}

/// The queue register at this address, as an offset from the base of its queue.
struct QueueRegister {
    std::uint32_t queue = 0;
    std::uint32_t offset = 0;
};

std::optional<QueueRegister> queue_register(std::uint32_t address, std::uint32_t queues) {
    const std::uint32_t base = spec::queue_reg(0, 0);
    if (address < base || address >= spec::queue_reg(queues, 0)) {
        return std::nullopt;
    }
    return QueueRegister{.queue = (address - base) / REG_QUEUE_STRIDE,
                         .offset = (address - base) % REG_QUEUE_STRIDE};
}

}  // namespace

void RegisterCheck::observe(const Observation& entry, const Timeline& before) {
    const DeviceView& device = before.device;
    check_overdue(entry, before);
    check_wait(entry, before);
    if (!is_device_side(entry.kind) || entry.time_ns != now_ns_) {
        owed_ = {};
        given_ = {};
        now_ns_ = entry.time_ns;
    }
    switch (entry.kind) {
        case Observed::cpu_start:
            check_start(entry);
            break;
        case Observed::read:
            check_read(entry, device);
            break;
        case Observed::write:
            if (entry.address == spec::reg(REG_SW_RESTART) && entry.value == spec::kRestartKey) {
                restart_ = spec::kCauseSoftware;
            } else if (entry.address == spec::reg(REG_PANIC)) {
                restart_ = spec::kCausePanic;
            }
            break;
        case Observed::level:
            check_level(entry, device);
            break;
        case Observed::pending:
        case Observed::lost:
            check_bits(entry, device);
            break;
        case Observed::fault:
            fail(entry, "address map", "fault", "none",
                 std::format("{} with value {}", hex(entry.address), hex(entry.value)));
            break;
        default:
            break;
    }
}

/// Things that had to happen before this entry.
void RegisterCheck::check_overdue(const Observation& entry, const Timeline& before) {
    if (!started_) {
        return;
    }
    if (restart_ && (entry.kind != Observed::cpu_start || entry.value != *restart_)) {
        fail(entry, "SW_RESTART, PANIC", "CPU start directly after the write",
             std::format("cause {}", *restart_), "another entry");
    }
    restart_.reset();

    // What is due at the time of an access comes before the access.
    const auto overdue = [&](std::uint64_t due_ns) {
        return entry.time_ns > due_ns || (is_access(entry.kind) && entry.time_ns == due_ns);
    };
    if (const std::uint64_t due = before.device.watchdog_due_ns(); overdue(due)) {
        fail(entry, "WDOG_FEED", "restart by the watchdog", std::format("at {} ns", due),
             "still running");
    }
    if (const auto due = before.device.timer_due_ns(); due && overdue(*due)) {
        fail(entry, "DEV-01", "the timer fires", std::format("at {} ns", *due), "not fired");
    }
    if (!owed_.empty() && (!is_device_side(entry.kind) || entry.time_ns != now_ns_)) {
        fail(entry, "DEV-04", "pending bit after a change of level",
             owed_.queues != 0 ? std::format("queues {}", hex(owed_.queues))
                               : event_names(owed_.events),
             "neither set nor recorded as lost");
    }
}

void RegisterCheck::check_wait(const Observation& entry, const Timeline& before) {
    if (woke_without_event_ && entry.kind != Observed::closed) {
        fail(entry, "loop", "EV_PENDING at the end of the wait", "not 0", "0");
    }
    woke_without_event_ = false;
    if (before.cpu.phase() != Phase::waiting) {
        wait_over_ns_.reset();
        return;
    }
    if (before.device.events() != 0 && !wait_over_ns_) {
        // The entry before this one set the bit, or began the wait.
        wait_over_ns_ = now_ns_;
    }
    if (wait_over_ns_ && entry.time_ns > *wait_over_ns_) {
        fail(entry, "loop", "end of the wait", std::format("at {} ns", *wait_over_ns_), "later");
    }
    if (entry.kind == Observed::wait_end) {
        sampled();
        woke_without_event_ = before.device.events() == 0;
    }
}

void RegisterCheck::check_start(const Observation& entry) {
    sampled();
    if (!started_ && entry.value != spec::kCausePowerOn) {
        fail(entry, "START_CAUSE", "first CPU start", "0", std::to_string(entry.value));
    }
    if (entry.value > spec::kCausePanic) {
        fail(entry, "START_CAUSE", "cause", "0 to 3", std::to_string(entry.value));
    }
    if (started_ && entry.value == spec::kCausePowerOn) {
        fail(entry, "START_CAUSE", "cause of a restart", "1 to 3", "0");
    }
    started_ = true;
}

void RegisterCheck::check_read(const Observation& entry, const DeviceView& device) {
    const auto expected = device.value(entry.address, entry.time_ns);
    if (!expected) {
        return;
    }
    sampled();
    if (entry.value != *expected) {
        fail(entry, "register contents", std::format("read of {}", hex(entry.address)),
             hex(*expected), hex(entry.value));
    }
}

void RegisterCheck::check_level(const Observation& entry, const DeviceView& device) {
    sampled();
    Bits set;
    const std::uint32_t offset = entry.address - REGISTER_BASE;
    if (const auto instead = possible_instead(offset, entry.value, device.numbers())) {
        fail(entry, "possible values", std::format("level of {}", hex(entry.address)),
             std::string{*instead}, hex(entry.value));
    }
    switch (offset) {
        case REG_TIMER_ON: {
            const auto due = device.timer_due_ns();
            if (entry.value != 0 || due != entry.time_ns) {
                fail(entry, "DEV-01", "the timer fires",
                     due ? std::format("at {} ns", *due) : std::string{"not, it is not armed"},
                     std::format("TIMER_ON {} at {} ns", entry.value, entry.time_ns));
            }
            set.events = spec::bit(EVENT_TIMER);
            break;
        }
        case REG_ERR_STICKY:
            // The level is "ERR_STICKY not 0". One more bit need not set the event.
            if (device.value(entry.address, entry.time_ns) == 0) {
                set.events = spec::bit(EVENT_FATAL);
            }
            break;
        case REG_HOST_STATE:
            set.events = spec::bit(EVENT_HOST);
            break;
        case REG_CC_STATE:
        case REG_CC_SEQ:
            set.events = spec::bit(EVENT_CTRL);
            break;
        case REG_TBL_OLDEST:
        case REG_TBL_GEN: {
            const auto oldest = device.value(spec::reg(REG_TBL_OLDEST), entry.time_ns);
            const auto newest = device.value(spec::reg(REG_TBL_GEN), entry.time_ns);
            if (oldest && newest) {
                const std::uint32_t other = offset == REG_TBL_OLDEST ? *newest : *oldest;
                if ((*oldest == *newest) != (entry.value == other)) {
                    set.events = spec::bit(EVENT_TABLE);
                }
            }
            break;
        }
        case REG_MB_STATE:
            set.events = spec::bit(EVENT_MBOX);
            break;
        case REG_LINK_STATE:
        case REG_LINK_RATE:
            set.events = spec::bit(EVENT_LINK);
            break;
        case REG_TIME_US:
        case REG_TIME_S:
            fail(entry, "record", "level", "every register except the time", hex(entry.address));
            break;
        default:
            if (const auto found = queue_register(entry.address, device.numbers().queues());
                found && (found->offset == REG_Q_STATE || found->offset == REG_Q_HOST)) {
                set.queues = 1U << found->queue;
            }
            break;
    }
    owed_.events |= set.events & ~given_.events;
    owed_.queues |= set.queues & ~given_.queues;
}

void RegisterCheck::check_bits(const Observation& entry, const DeviceView& device) {
    const bool queues = entry.address == spec::reg(REG_QUEUE_PENDING);
    const std::uint32_t legal = queues ? device.numbers().queue_mask() : spec::kAllEvents;
    if ((!queues && entry.address != spec::reg(REG_EV_PENDING)) || entry.value == 0 ||
        (entry.value & ~legal) != 0) {
        fail(entry, "record", "pending bits", "bits of EV_PENDING or QUEUE_PENDING",
             std::format("{} of {}", hex(entry.value), hex(entry.address)));
    }
    std::uint32_t& given = queues ? given_.queues : given_.events;
    std::uint32_t& owed = queues ? owed_.queues : owed_.events;
    given |= entry.value;
    owed &= ~entry.value;
}

}  // namespace nic::checks
