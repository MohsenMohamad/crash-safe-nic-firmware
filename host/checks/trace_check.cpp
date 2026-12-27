#include "host/checks/trace_check.hpp"

#include <cstdint>
#include <format>
#include <optional>
#include <string>

#include "host/checks/check.hpp"
#include "host/checks/device_view.hpp"
#include "host/checks/pass_view.hpp"
#include "host/checks/spec.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"

namespace nic::checks {
namespace {

constexpr std::uint32_t kTraceEnd =
    spec::kTraceBase + (spec::kTraceRecords * spec::kTraceRecordSize);

std::string words(std::optional<std::uint32_t> time, std::optional<std::uint32_t> rest) {
    const auto word = [](std::optional<std::uint32_t> value) {
        return value ? hex(*value) : std::string{"unknown"};
    };
    return std::format("{} {}", word(time), word(rest));
}

constexpr std::uint32_t kCommandRead = 4;
constexpr std::uint32_t kCommandDone = 5;

}  // namespace

void TraceCheck::observe(const Observation& entry, const Timeline& before) {
    if (!before.device.identity_matches()) {
        return;
    }
    if (before.stage >= 2) {
        follow_command(entry, before);
    }
    if (before.part >= 1 && entry.kind != Observed::read) {
        follow_queues(entry, before);
    }
    switch (entry.kind) {
        case Observed::cpu_start:
            expected_ = {spec::trace_word(spec::kTraceStart, entry.value)};
            emptied_ = false;
            break;
        case Observed::pass_begin:
            if (before.cpu.phase() == Phase::start) {
                check_end(entry, before);
            }
            expected_.clear();
            break;
        case Observed::pass_end:
            check_end(entry, before);
            break;
        case Observed::write:
            if (entry.address == spec::kTraceMagicAddress) {
                check_header(entry, before);
            } else if (entry.address == spec::kTraceCountAddress) {
                check_count(entry, before);
            } else if (entry.address >= spec::kTraceBase && entry.address < kTraceEnd) {
                check_slot(entry, before);
            } else if (before.cpu.phase() == Phase::pass && !before.cpu.served() &&
                       entry.address == spec::reg(REG_EV_PENDING)) {
                // FATAL, HOST and LINK write a record when they are served.
                for (const std::uint32_t event : {EVENT_FATAL, EVENT_HOST, EVENT_LINK}) {
                    if (entry.value == spec::bit(event)) {
                        expected_ = {spec::trace_word(spec::kTraceEventServed, event)};
                    }
                }
            }
            break;
        default:
            break;
    }
}

/// Record 4 when an execution begins, record 5 behind CC_DONE.
void TraceCheck::follow_command(const Observation& entry, const Timeline& before) {
    const auto& command = before.host.command();
    if (entry.kind == Observed::read && before.cpu.phase() == Phase::pass &&
        before.cpu.served() == EVENT_CTRL && !before.command.started() && command &&
        entry.address == spec::reg(REG_CC_STATE) && (entry.value & 1U) != 0) {
        expected_.push_back(spec::trace_word(
            kCommandRead, command->bytes[1] | (std::uint32_t{command->bytes[0]} << 8U)));
    }
    if (before.device.completes_command(entry)) {
        expected_.push_back(spec::trace_word(kCommandDone, (entry.value >> 16U) & 0xFFU));
    }
}

/// Record 3 for each queue command, record 6 behind RESET_DONE.
void TraceCheck::follow_queues(const Observation& entry, const Timeline& before) {
    if (entry.kind == Observed::pass_begin || entry.kind == Observed::cpu_start) {
        queue_commands_.clear();
    }
    const auto written = spec::queue_register(entry.address, before.device.numbers().queues());
    if (entry.kind == Observed::write && written && written->offset == REG_Q_CMD) {
        --queue_commands_[spec::trace_word(spec::kTraceQueueCommand, entry.value, written->queue)];
    }
    if (before.device.completes_reset(entry)) {
        expected_.push_back(spec::trace_word(spec::kTraceResetDone, 0));
    }
}

void TraceCheck::check_header(const Observation& entry, const Timeline& before) {
    sampled();
    const auto magic = before.device.value(spec::kTraceMagicAddress, entry.time_ns);
    if (entry.value != spec::kTraceMagic) {
        fail(entry, "TRC-01", "magic of the trace", hex(spec::kTraceMagic), hex(entry.value));
    } else if (magic != spec::kTraceMagic && !emptied_) {
        fail(entry, "TRC-01", "repair of the header", "count 0 before the magic",
             "the magic first");
    }
}

void TraceCheck::check_count(const Observation& entry, const Timeline& before) {
    const auto magic = before.device.value(spec::kTraceMagicAddress, entry.time_ns);
    const auto count = before.device.value(spec::kTraceCountAddress, entry.time_ns);
    if (magic != spec::kTraceMagic) {
        if (before.cpu.phase() != Phase::start || entry.value != 0) {
            fail(entry, "TRC-01", "count without a valid magic", "0 in the start sequence",
                 std::to_string(entry.value));
        } else if (!magic) {
            fail(entry, "TRC-01", "repair of the header", "after the magic was read",
                 "the magic was not read");
        }
        emptied_ = true;
        return;
    }
    if (!count || entry.value != *count + 1) {
        fail(entry, "TRC-01", "count of records",
             count ? std::to_string(*count + 1) : std::string{"read first"},
             std::to_string(entry.value));
        return;
    }
    check_record(entry, before, *count);
}

void TraceCheck::check_record(const Observation& entry, const Timeline& before,
                              std::uint32_t index) {
    sampled();
    const std::uint32_t slot =
        spec::kTraceBase + ((index % spec::kTraceRecords) * spec::kTraceRecordSize);
    const auto time = before.device.value(slot, entry.time_ns);
    const auto rest = before.device.value(slot + 4, entry.time_ns);
    const auto pass_time = before.cpu.pass_time();
    const std::uint32_t code = rest.value_or(0) & 0xFFU;
    const bool of_command = code == kCommandRead || code == kCommandDone;
    const bool of_queues = code == spec::kTraceQueueCommand || code == spec::kTraceResetDone;
    const bool of_later_stage = code > spec::kTraceEventServed && code <= spec::kTraceLastCode &&
                                (before.stage < 2 || !of_command) &&
                                (before.part < 1 || !of_queues);
    if (of_later_stage && time && time == pass_time) {
        return;
    }
    if (before.part >= 1 && code == spec::kTraceQueueCommand && time && time == pass_time) {
        ++queue_commands_[rest.value_or(0)];
        ++records_;
        return;
    }
    if (expected_.empty()) {
        fail(entry, "TRC-01", std::format("record {}", index), "none, or one record only",
             words(time, rest));
        return;
    }
    if (!time || time != pass_time || rest != expected_.front()) {
        fail(entry, "TRC-01", std::format("record {}", index), words(pass_time, expected_.front()),
             words(time, rest));
    }
    ++records_;
    expected_.pop_front();
}

/// Only the slot of the next record may change. The others are already counted.
void TraceCheck::check_slot(const Observation& entry, const Timeline& before) {
    const auto magic = before.device.value(spec::kTraceMagicAddress, entry.time_ns);
    const auto count = before.device.value(spec::kTraceCountAddress, entry.time_ns);
    const std::uint32_t slot = (entry.address - spec::kTraceBase) / spec::kTraceRecordSize;
    if (magic != spec::kTraceMagic || !count) {
        fail(entry, "TRC-01", "write to a record", "after magic and count are known", "before");
    } else if (slot != *count % spec::kTraceRecords) {
        fail(entry, "TRC-01", "slot of the next record",
             std::to_string(*count % spec::kTraceRecords), std::to_string(slot));
    }
}

void TraceCheck::check_end(const Observation& entry, const Timeline& before) {
    if (!expected_.empty()) {
        fail(entry, "TRC-01", "record of this pass or start",
             words(before.cpu.pass_time(), expected_.front()), "not written");
    }
    for (const auto& [record, more] : queue_commands_) {
        if (more != 0) {
            fail(entry, "TRC-01", "record of a queue command",
                 more < 0 ? words(before.cpu.pass_time(), record) : std::string{"none"},
                 more < 0 ? std::string{"not written"} : words(before.cpu.pass_time(), record));
        }
    }
}

}  // namespace nic::checks
