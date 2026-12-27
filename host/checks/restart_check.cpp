#include "host/checks/restart_check.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "host/checks/check.hpp"
#include "host/checks/pass_view.hpp"
#include "host/checks/spec.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"

namespace nic::checks {
namespace {

constexpr std::uint32_t kEventRing = 0x40020200;
constexpr std::uint32_t kEventRingBytes = 512;

/// Steps 1 to 6 of the start sequence write nothing else. WDOG_FEED belongs to
/// CHK-TIME.
bool start_may_write(std::uint32_t address) {
    switch (address) {
        case spec::reg(REG_FEAT_OFFER_LOW):
        case spec::reg(REG_FEAT_OFFER_HIGH):
        case spec::reg(REG_TIMER_CMP):
        case spec::reg(REG_TIMER_ON):
        case spec::reg(REG_FW_STATE):
        case spec::reg(REG_HOST_STATUS):
        case spec::reg(REG_EVT_HEAD):
        case spec::reg(REG_WDOG_FEED):
            return true;
        default:
            return (address >= RETAINED_BASE && address - RETAINED_BASE < RETAINED_SIZE) ||
                   (address >= kEventRing && address - kEventRing < kEventRingBytes);
    }
}

bool was_read(std::span<const Access> accesses, std::uint32_t address) {
    return std::ranges::any_of(
        accesses, [&](const Access& access) { return !access.write && access.address == address; });
}

std::string describe(const Observation& entry) {
    static constexpr std::array<std::string_view, 29> kKinds = {
        "cpu_start",      "pass_begin",   "pass_end",        "wait_begin",
        "wait_end",       "read",         "write",           "level",
        "pending",        "lost",         "fault",           "closed",
        "classify_begin", "classify_end", "config_read",     "available_index",
        "fetch",          "dma_begin",    "dma_end",         "guest_write",
        "used_element",   "used_index",   "available_flags", "notify",
        "config_notify",  "frame_sent",   "frame_end",       "discard",
        "refused"};
    const auto kind = kKinds.at(std::to_underlying(entry.kind));
    return std::format("{} {} {} {:#x} at {} ns", kind, hex(entry.address), hex(entry.value),
                       entry.guest, entry.time_ns);
}

bool equal(const Observation& one, const Observation& other) {
    return one.number == other.number && one.time_ns == other.time_ns &&
           one.address == other.address && one.value == other.value && one.kind == other.kind &&
           one.guest == other.guest;
}

}  // namespace

void RestartCheck::observe(const Observation& entry, const Timeline& before) {
    if (entry.kind == Observed::cpu_start) {
        failed_written_ = false;
        return;
    }
    if (!before.device.identity_matches()) {
        check_wrong_hardware(entry, before);
    }
    if (entry.kind == Observed::write && before.cpu.phase() == Phase::start) {
        check_start_write(entry, before);
    }
    if (entry.kind == Observed::write && entry.address == spec::reg(REG_PANIC)) {
        fail(entry, "SYS-08", "internal check of the firmware", "never fails", "PANIC is written");
    }
}

void RestartCheck::check_start_write(const Observation& entry, const Timeline& before) {
    sampled();
    const auto accesses = before.cpu.accesses();
    if (!was_read(accesses, spec::reg(REG_HW_ID)) || !was_read(accesses, spec::reg(REG_HW_CAPS))) {
        fail(entry, "start step 1", "HW_ID and HW_CAPS", "read before the first write",
             std::format("{} := {}", hex(entry.address), hex(entry.value)));
    }
    if (!before.device.identity_matches()) {
        return;
    }
    if (!start_may_write(entry.address)) {
        fail(entry, "STA-01", "write in the start sequence",
             "no event, queue command, rate or setting",
             std::format("{} := {}", hex(entry.address), hex(entry.value)));
    }
    if (entry.address == spec::reg(REG_FW_STATE) && entry.value != spec::kReady) {
        fail(entry, "start step 6", "FW_STATE", "1", std::to_string(entry.value));
    }
}

/// FW_STATE 2 is the only write of the start. After it each pass is one feed.
void RestartCheck::check_wrong_hardware(const Observation& entry, const Timeline& before) {
    const PassView& cpu = before.cpu;
    const bool feed = entry.kind == Observed::write && entry.address == spec::reg(REG_WDOG_FEED);
    if (cpu.phase() == Phase::start) {
        if (entry.kind == Observed::write) {
            if (failed_written_ || entry.address != spec::reg(REG_FW_STATE) ||
                entry.value != spec::kFailed) {
                fail(entry, "start step 1", "write on wrong hardware", "FW_STATE := 2 only",
                     std::format("{} := {}", hex(entry.address), hex(entry.value)));
            }
            failed_written_ = true;
        } else if (entry.kind == Observed::pass_begin && !failed_written_) {
            fail(entry, "start step 1", "FW_STATE on wrong hardware", "2", "not written");
        }
        return;
    }
    if (cpu.phase() != Phase::pass) {
        return;
    }
    if (entry.kind == Observed::read || entry.kind == Observed::write) {
        sampled();
        if (!feed || !cpu.accesses().empty()) {
            fail(entry, "start step 1", "pass on wrong hardware", "one access, WDOG_FEED",
                 feed ? std::string{"a second access"}
                      : std::format("an access to {}", hex(entry.address)));
        }
    } else if (entry.kind == Observed::pass_end && cpu.accesses().empty()) {
        fail(entry, "start step 1", "pass on wrong hardware", "one access, WDOG_FEED", "none");
    }
}

std::optional<std::string> first_difference(std::span<const Observation> one,
                                            std::span<const Observation> other) {
    const std::size_t common = std::min(one.size(), other.size());
    for (std::size_t i = 0; i < common; ++i) {
        if (!equal(one[i], other[i])) {
            return std::format("entry {}: {} | {}", i, describe(one[i]), describe(other[i]));
        }
    }
    if (one.size() != other.size()) {
        return std::format("one record has {} entries, the other {}", one.size(), other.size());
    }
    return std::nullopt;
}

}  // namespace nic::checks
