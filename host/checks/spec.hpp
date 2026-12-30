#pragma once

#include <array>
#include <bit>
#include <cstdint>
#include <optional>
#include <string_view>

#include "interface/registers.h"
#include "interface/testbench.hpp"

/// The numbers of docs/spec that the checks compare with. Only offsets and event
/// numbers come from interface/, so that a wrong value shows.
namespace nic::checks::spec {

struct Numbers {
    std::uint32_t pairs = 0;
    std::uint32_t unicast = 0;
    std::uint32_t multicast = 0;
    std::uint32_t link_rate_kbit = 0;

    [[nodiscard]] constexpr std::uint32_t queues() const { return (2 * pairs) + 1; }
    [[nodiscard]] constexpr std::uint32_t queue_mask() const { return (1U << queues()) - 1; }
};

[[nodiscard]] constexpr Numbers numbers(Profile profile) {
    if (profile == Profile::small) {
        return {.pairs = 2, .unicast = 2, .multicast = 2, .link_rate_kbit = 1'000'000};
    }
    return {.pairs = 4, .unicast = 16, .multicast = 32, .link_rate_kbit = 10'000'000};
}

inline constexpr std::uint32_t kHwId = 0x4E494331;
inline constexpr std::uint8_t kInterfaceVersion = 1;
inline constexpr std::uint32_t kRestartKey = 0x52535430;

/// Bits 5, 16 to 19, 22, 23, 32, 53 and 60 (HIF-01).
inline constexpr std::uint32_t kFeaturesLow = 0x00CF0020;
inline constexpr std::uint32_t kFeaturesHigh = 0x10200001;

// START_CAUSE
inline constexpr std::uint32_t kCausePowerOn = 0;
inline constexpr std::uint32_t kCauseWatchdog = 1;
inline constexpr std::uint32_t kCauseSoftware = 2;
inline constexpr std::uint32_t kCausePanic = 3;

// FW_STATE
inline constexpr std::uint32_t kReady = 1;
inline constexpr std::uint32_t kFailed = 2;

// HOST_STATE
inline constexpr std::uint32_t kResetRequest = 1;
inline constexpr std::uint32_t kDriverOk = 2;

// Q_STATE, Q_CMD
inline constexpr std::uint32_t kDisabled = 0;
inline constexpr std::uint32_t kRun = 1;
inline constexpr std::uint32_t kStopping = 2;
inline constexpr std::uint32_t kAborting = 3;
inline constexpr std::uint32_t kHalted = 4;
inline constexpr std::uint32_t kError = 5;
inline constexpr std::uint32_t kStartQueue = 1;
inline constexpr std::uint32_t kStopQueue = 2;
inline constexpr std::uint32_t kAbortQueue = 3;
inline constexpr std::uint32_t kResumeQueue = 4;
inline constexpr std::uint32_t kReleaseQueue = 5;
inline constexpr std::uint32_t kForceQueue = 6;
/// Q_BURST at power-on and before each START (QRC-04).
inline constexpr std::uint32_t kStartBurst = 3'036;

// Time
inline constexpr std::uint64_t kAccessNs = 100;
inline constexpr std::uint64_t kNsPerUs = 1'000;
inline constexpr std::uint64_t kNsPerSecond = 1'000'000'000;
inline constexpr std::uint64_t kWatchdogNs = 100'000'000;
inline constexpr std::uint64_t kStartLimitNs = 10'000'000;
inline constexpr std::uint64_t kLostEventLimitNs = 15'000'000;
inline constexpr std::uint64_t kCommandLimitNs = 10'000'000;
/// BEH-05
inline constexpr std::uint64_t kLongestStepNs = 1'000'000;
inline constexpr std::uint64_t kWaitLimitNs = 3'300'000;
inline constexpr std::uint32_t kSweepPeriodUs = 10'000;
inline constexpr std::uint32_t kSweepAgeLimitUs = 50'000;
/// The deadline of STOPPING and ABORTING, and the age of a stuck operation.
inline constexpr std::uint32_t kDeadlineUs = 20'000;
/// What a check allows on both sides of a deadline.
inline constexpr std::uint32_t kDeadlineToleranceUs = 100;
/// QRC-03, RST-05, the report of stuck DMA, and CCX-05 with one stuck operation and for
/// each further one of the control queue.
inline constexpr std::uint64_t kStopLimitNs = 60'000'000;
inline constexpr std::uint64_t kResetLimitNs = 40'000'000;
inline constexpr std::uint64_t kStuckLimitNs = 35'000'000;
inline constexpr std::uint64_t kStuckCommandLimitNs = 120'000'000;
inline constexpr std::uint64_t kFurtherStuckLimitNs = 95'000'000;

// Loop
inline constexpr std::uint32_t kAccessesPerPass = 256;
inline constexpr std::uint64_t kRotatingEvery = 4;
inline constexpr std::uint32_t kAllEvents = 0xFF;
/// Bit 2 of EV_PENDING is read-only.
inline constexpr std::uint32_t kClearableEvents = 0xFB;
/// DEV-06: a CPU start sets every event bit except TIMER.
inline constexpr std::uint32_t kEventsAfterStart = 0xDF;

/// Offset of the first counter.
inline constexpr std::uint32_t kCounters = 0x500;

// Trace
inline constexpr std::uint32_t kTraceMagicAddress = 0x40030FF8;
inline constexpr std::uint32_t kTraceCountAddress = 0x40030FFC;
inline constexpr std::uint32_t kTraceBase = 0x40031000;
inline constexpr std::uint32_t kTraceRecords = 256;
inline constexpr std::uint32_t kTraceRecordSize = 8;
inline constexpr std::uint32_t kTraceMagic = 0x54524143;
inline constexpr std::uint32_t kTraceStart = 1;
inline constexpr std::uint32_t kTraceEventServed = 2;
inline constexpr std::uint32_t kTraceQueueCommand = 3;
inline constexpr std::uint32_t kTraceResetDone = 6;
inline constexpr std::uint32_t kTraceLastCode = 10;
inline constexpr std::uint32_t kNoQueue = 0xFF;

[[nodiscard]] constexpr std::uint32_t trace_word(std::uint32_t code, std::uint32_t argument,
                                                 std::uint32_t queue = kNoQueue) {
    return code | (queue << 8U) | (argument << 16U);
}

inline constexpr std::array<std::string_view, EVENT_COUNT> kEventNames = {
    "FATAL", "HOST", "QUEUE", "CTRL", "TABLE", "TIMER", "MBOX", "LINK"};

[[nodiscard]] constexpr std::uint32_t bit(std::uint32_t event) { return 1U << event; }

/// The numbers of the bits that are set, the lowest first: `for (n : SetBits(mask))`.
class SetBits {
  public:
    class Iterator {
      public:
        constexpr explicit Iterator(std::uint32_t left) : left_{left} {}
        [[nodiscard]] constexpr std::uint32_t operator*() const {
            return static_cast<std::uint32_t>(std::countr_zero(left_));
        }
        constexpr Iterator& operator++() {
            left_ &= left_ - 1;
            return *this;
        }
        [[nodiscard]] constexpr bool operator==(const Iterator&) const = default;

      private:
        std::uint32_t left_;
    };

    constexpr explicit SetBits(std::uint32_t mask) : mask_{mask} {}
    [[nodiscard]] constexpr Iterator begin() const { return Iterator{mask_}; }
    [[nodiscard]] static constexpr Iterator end() { return Iterator{0}; }

  private:
    std::uint32_t mask_;
};

[[nodiscard]] constexpr std::uint32_t reg(std::uint32_t offset) {
    return std::uint32_t{REGISTER_BASE} + offset;
}

[[nodiscard]] constexpr std::uint32_t queue_reg(std::uint32_t queue, std::uint32_t offset) {
    return reg(REG_QUEUE_BASE) + (queue * REG_QUEUE_STRIDE) + offset;
}

/// The queue register at an address, as an offset from the base of its queue.
struct QueueRegister {
    std::uint32_t queue = 0;
    std::uint32_t offset = 0;
};
[[nodiscard]] constexpr std::optional<QueueRegister> queue_register(std::uint32_t address,
                                                                    std::uint32_t queues) {
    const std::uint32_t base = queue_reg(0, 0);
    if (address < base || address >= queue_reg(queues, 0)) {
        return std::nullopt;
    }
    return QueueRegister{.queue = (address - base) / REG_QUEUE_STRIDE,
                         .offset = (address - base) % REG_QUEUE_STRIDE};
}

/// The comparison of DEV-01.
[[nodiscard]] constexpr bool reached(std::uint32_t now, std::uint32_t deadline) {
    return now - deadline < 0x80000000U;
}

}  // namespace nic::checks::spec
