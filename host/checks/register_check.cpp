#include "host/checks/register_check.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <utility>

#include "host/checks/check.hpp"
#include "host/checks/device_view.hpp"
#include "host/checks/host_view.hpp"
#include "host/checks/limits.hpp"
#include "host/checks/pass_view.hpp"
#include "host/checks/record_check.hpp"
#include "host/checks/settings_view.hpp"
#include "host/checks/spec.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/settings.h"

namespace nic::checks {
namespace {

bool is_access(Observed kind) { return kind == Observed::read || kind == Observed::write; }

/// An entry of the device side, which may belong to the same instant as the last one.
bool is_device_side(Observed kind) {
    switch (kind) {
        case Observed::level:
        case Observed::pending:
        case Observed::lost:
        case Observed::classify_begin:
        case Observed::classify_end:
        case Observed::config_read:
            return true;
        default:
            // Everything about rings and DMA.
            return kind >= Observed::available_index;
    }
}

}  // namespace

void RegisterCheck::observe(const Observation& entry, const Timeline& before) {
    const DeviceView& device = before.device;
    check_overdue(entry, before);
    check_wait(entry, before);
    if (before.stage >= 2) {
        check_stage_2(entry, before);
    }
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
            if (const auto started = device.queue_started_by(entry)) {
                owe(device.events_caused_by(entry), 1U << *started);
            } else {
                owe(device.events_caused_by(entry), 0);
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
            // Decision 33 holds from stage 2 on. Before it the level was "ERR_STICKY not
            // 0", and one more bit need not set the event.
            if (device.stage() >= 2 || device.value(entry.address, entry.time_ns) == 0) {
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
            if (const auto found = spec::queue_register(entry.address, device.numbers().queues());
                found && (found->offset == REG_Q_STATE || found->offset == REG_Q_HOST)) {
                set.queues = 1U << found->queue;
            }
            break;
    }
    owe(set.events, set.queues);
}

void RegisterCheck::owe(std::uint32_t events, std::uint32_t queues) {
    owed_.events |= events & ~given_.events;
    owed_.queues |= queues & ~given_.queues;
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

void RegisterCheck::check_stage_2(const Observation& entry, const Timeline& before) {
    check_settled(entry, before);
    check_shown_bank(entry, before);
    if (!before.host.frames().empty()) {
        check_frames_due(entry, before.host);
    }
    switch (entry.kind) {
        case Observed::read:
        case Observed::write:
            check_access(entry, before);
            break;
        case Observed::level:
            check_slot_level(entry, before);
            break;
        case Observed::pass_end:
            if (before.device.settings().open()) {
                fail(entry, "TBL-04", "transaction at the end of a pass", "none", "open");
            }
            break;
        case Observed::classify_begin:
        case Observed::classify_end:
            check_frame(entry, before);
            break;
        default:
            break;
    }
}

/// The entries of one change have a free order. Behind them TBL_OLDEST is right.
void RegisterCheck::check_settled(const Observation& entry, const Timeline& before) {
    if (!started_ || (is_device_side(entry.kind) && entry.time_ns == now_ns_)) {
        return;
    }
    const std::uint32_t expected =
        before.device.oldest_held() - (before.host.holds_old_generation() ? 1U : 0U);
    const auto actual = before.device.value(spec::reg(REG_TBL_OLDEST), now_ns_);
    if (actual != expected) {
        fail(entry, "TBL_OLDEST", "oldest generation held", hex(expected), hex(actual.value_or(0)));
    }
}

void RegisterCheck::check_access(const Observation& entry, const Timeline& before) {
    if (frame_began_ns_ == entry.time_ns) {
        fail(entry, "BEH-01", "firmware access and arrival of a frame at one time",
             "the access first", "the frame first");
    }
    const DeviceView& device = before.device;
    if (entry.address >= COMMAND_BASE && entry.address - COMMAND_BASE < COMMAND_SIZE) {
        check_command_window(entry, before.host);
    }
    if (entry.address >= SETTINGS_BASE && entry.address - SETTINGS_BASE < 0x1000 &&
        !device.settings().listed(entry.address - SETTINGS_BASE)) {
        fail(entry, "address map",
             entry.kind == Observed::write ? "write to the settings window"
                                           : "read of the settings window",
             "a listed offset", hex(entry.address));
    }
    if (cpu_ == Cpu::firmware && entry.kind == Observed::write) {
        check_misuse(entry, device);
    }
}

void RegisterCheck::check_misuse(const Observation& entry, const DeviceView& device) {
    // A refused CC_DONE belongs to CHK-ACK, and a queue command to CHK-QUEUE.
    const auto queue = spec::queue_register(entry.address, device.numbers().queues());
    if (device.misuse_of(entry) == 0 || entry.address == spec::reg(REG_CC_DONE) || queue) {
        return;
    }
    if (entry.address == spec::reg(REG_RESET_DONE)) {
        fail(entry, "QUE-05", "write of RESET_DONE", "a requested reset, and every queue DISABLED",
             "refused");
        return;
    }
    if (entry.address == spec::reg(REG_TBL_CTL) && !device.settings().open() && entry.value == 1) {
        fail(entry, "TBL-03", "BEGIN", "TBL_OLDEST equals TBL_GEN",
             std::format("{} and {}", hex(device.value(spec::reg(REG_TBL_OLDEST), 0).value_or(0)),
                         hex(device.generation())));
        return;
    }
    fail(entry, "transaction", std::format("write of {}", hex(entry.address)),
         device.settings().open() ? "no BEGIN in an open transaction" : "an open transaction",
         device.settings().open() ? "BEGIN" : "none");
}

void RegisterCheck::check_step(const Observation& last, std::uint64_t from_ns,
                               std::uint64_t to_ns) {
    sampled();
    if (to_ns > from_ns && to_ns - from_ns > spec::kLongestStepNs) {
        fail(last, "BEH-05", "step under the guest clock", "1,000,000 ns at most",
             std::format("from {} to {} ns", from_ns, to_ns));
    }
}

/// The bytes of the command. Those behind it are not defined.
void RegisterCheck::check_command_window(const Observation& entry, const HostView& host) {
    if (entry.kind != Observed::read || !host.command()) {
        return;
    }
    const auto& bytes = host.command()->bytes;
    const std::uint32_t offset = entry.address - COMMAND_BASE;
    std::uint32_t mask = 0;
    std::uint32_t expected = 0;
    for (std::uint32_t i = 0; i < 4 && offset + i < bytes.size(); ++i) {
        mask |= 0xFFU << (8 * i);
        expected |= std::uint32_t{bytes[offset + i]} << (8 * i);
    }
    if (mask == 0) {
        return;
    }
    sampled();
    if ((entry.value & mask) != expected) {
        fail(entry, "command window", std::format("read of {}", hex(entry.address)), hex(expected),
             hex(entry.value & mask));
    }
}

void RegisterCheck::check_slot_level(const Observation& entry, const Timeline& before) {
    const auto& command = before.host.command();
    if (!command) {
        return;
    }
    const auto size = static_cast<std::uint32_t>(
        std::min<std::size_t>(command->bytes.size(), kCommandBytes.largest));
    const std::uint32_t state = full_slot(size) | (command->bytes.size() > size ? 2U : 0U);
    const auto require = [&](std::uint32_t expected) {
        if (entry.value != expected) {
            fail(entry, "command slot", std::format("level of {}", hex(entry.address)),
                 hex(expected), hex(entry.value));
        }
    };
    if (entry.address == spec::reg(REG_CC_STATE)) {
        require(state);
    } else if (entry.address == spec::reg(REG_CC_SEQ)) {
        require(before.device.value(entry.address, entry.time_ns).value_or(0) + 1);
    }
}

/// Classifications begin and end at the times that the test gave.
void RegisterCheck::check_frames_due(const Observation& entry, const HostView& host) {
    for (const auto& [number, frame] : host.frames()) {
        const std::uint64_t due = frame.generation ? frame.end_ns : frame.arrival_ns;
        // At one time an end comes before the access, and an arrival behind it.
        const bool before_access =
            frame.generation && is_access(entry.kind) && frame.end_ns != frame.arrival_ns;
        if (entry.time_ns > due || (before_access && entry.time_ns == due)) {
            fail(entry, "BEH-01",
                 std::format("{} of the classification of frame {}",
                             frame.generation ? "end" : "start", number),
                 std::format("at {} ns", due), "later");
        }
    }
}

void RegisterCheck::check_frame(const Observation& entry, const Timeline& before) {
    sampled();
    const bool begins = entry.kind == Observed::classify_begin;
    if (begins) {
        // A frame can end a wait. The first access then comes behind it, at the same time.
        if (before.cpu.phase() != Phase::waiting || before.device.events() != 0) {
            frame_began_ns_ = entry.time_ns;
        }
        if (entry.value != before.device.generation()) {
            fail(entry, "RXC-02", std::format("generation of frame {}", entry.address),
                 hex(before.device.generation()), hex(entry.value));
        }
    }
    const auto& frames = before.host.frames();
    // An end comes before an arrival at the same time. So a frame whose classification
    // takes no time ends before the next one starts.
    const auto open = std::ranges::find_if(frames, [&](const auto& item) {
        return item.second.generation && item.second.end_ns <= entry.time_ns;
    });
    if (begins && open != frames.end()) {
        fail(entry, "BEH-01", "end and start of classifications at one time",
             std::format("the end of frame {} first", open->first),
             std::format("the start of frame {} first", entry.address));
        return;
    }
    const auto due = [&](const HostView::Frame& frame) {
        return begins ? frame.arrival_ns : frame.end_ns;
    };
    // The earliest one, and at one time the lowest number.
    const auto next = std::ranges::min_element(frames, {}, [&](const auto& item) {
        const bool ready = begins != item.second.generation.has_value();
        return std::pair{ready ? due(item.second) : ~std::uint64_t{0}, item.first};
    });
    if (next == frames.end() || next->first != entry.address ||
        due(next->second) != entry.time_ns) {
        fail(entry, "BEH-01", std::format("{} of a classification", begins ? "start" : "end"),
             next == frames.end()
                 ? std::string{"none"}
                 : std::format("frame {} at {} ns", next->first, due(next->second)),
             std::format("frame {} at {} ns", entry.address, entry.time_ns));
    }
}

/// `active_word` shows what the writes have left in the active bank.
void RegisterCheck::check_shown_bank(const Observation& entry, const Timeline& before) {
    if (before.host.shown() == banks_seen_) {
        return;
    }
    banks_seen_ = before.host.shown();
    for (const std::uint32_t offset : settings_offsets(before.device.numbers())) {
        const auto expected = before.device.settings().active(offset);
        const std::uint32_t actual = before.host.words().at(offset / 4);
        if (expected && actual != *expected) {
            fail(entry, "register contents",
                 std::format("active bank at {}", hex(SETTINGS_BASE + offset)), hex(*expected),
                 hex(actual));
            return;
        }
    }
}

}  // namespace nic::checks
