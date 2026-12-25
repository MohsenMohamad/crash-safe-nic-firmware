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

/// FATAL, HOST and LINK write a record when they are served.
std::optional<std::uint32_t> record_of(std::uint32_t event) {
    if (event == EVENT_FATAL || event == EVENT_HOST || event == EVENT_LINK) {
        return spec::trace_word(spec::kTraceEventServed, event);
    }
    return std::nullopt;
}

}  // namespace

void TraceCheck::observe(const Observation& entry, const Timeline& before) {
    if (!before.device.identity_matches()) {
        return;
    }
    switch (entry.kind) {
        case Observed::cpu_start:
            expected_ = spec::trace_word(spec::kTraceStart, entry.value);
            emptied_ = false;
            break;
        case Observed::pass_begin:
            if (before.cpu.phase() == Phase::start) {
                check_end(entry, before);
            }
            expected_.reset();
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
                for (const std::uint32_t event : {EVENT_FATAL, EVENT_HOST, EVENT_LINK}) {
                    if (entry.value == spec::bit(event)) {
                        expected_ = record_of(event);
                    }
                }
            }
            break;
        default:
            break;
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
    const bool of_later_stage = code > spec::kTraceEventServed && code <= spec::kTraceLastCode;
    if (of_later_stage && time && time == pass_time) {
        return;
    }
    if (!expected_) {
        fail(entry, "TRC-01", std::format("record {}", index), "none, or one record only",
             words(time, rest));
        return;
    }
    if (!time || time != pass_time || rest != expected_) {
        fail(entry, "TRC-01", std::format("record {}", index), words(pass_time, expected_),
             words(time, rest));
    }
    ++records_;
    expected_.reset();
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
    if (expected_) {
        fail(entry, "TRC-01", "record of this pass or start",
             words(before.cpu.pass_time(), expected_), "not written");
    }
}

}  // namespace nic::checks
