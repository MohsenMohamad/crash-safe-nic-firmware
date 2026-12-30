#pragma once

#include <array>
#include <compare>
#include <cstdint>
#include <map>
#include <optional>
#include <vector>

#include "adapter/memory_table.hpp"
#include "interface/registers.h"
#include "interface/settings.h"
#include "model/settings.hpp"
#include "model/virtqueue.hpp"

namespace nic {

enum class Cpu : std::uint8_t {
    started,  ///< The start sequence has not run since the last CPU start.
    running,  ///< In the start sequence, in a pass or between two passes.
    waiting,  ///< After an idle pass.
};

/// When something happens to a frame. At one time the frames follow each other by number.
struct Due {
    std::uint64_t time_ns = 0;
    std::uint64_t frame = 0;

    auto operator<=>(const Due&) const = default;
};

/// A frame before its arrival.
struct Arrival {
    std::vector<std::uint8_t> bytes;
    std::uint64_t classify_ns = 0;
};

/// A frame in classification. Its start decided everything but the end time.
struct Classification {
    std::uint32_t bank = 0;    ///< Held until the frame is dropped or its chain ends.
    std::uint32_t result = 0;  ///< As `classify_end` has it.
    std::vector<std::uint8_t> bytes;
};

/// A frame that has just got its queue pair, before the look at the ring.
struct ClassifiedFrame {
    ReceivedFrame frame;
    std::uint32_t pair = 0;
    std::vector<std::uint8_t> bytes;
};

/// Everything that changes after power-on, so that one copy holds all of it.
/// The registers have the power-on values of the device interface, except those
/// that depend on the profile.
struct State {
    std::uint64_t now_ns = 0;
    /// Entries recorded, which is the number of the next one. Mutable, because a question that
    /// makes no sense leaves a fault.
    mutable std::uint64_t entries = 0;
    bool closed = false;
    Cpu cpu = Cpu::started;

    std::uint32_t start_cause = 0;
    std::uint32_t boot_count = 0;
    std::uint64_t watchdog_due_ns = 0;
    std::uint32_t timer_cmp = 0;
    bool timer_on = false;
    std::uint32_t fw_state = 0;

    std::uint32_t events = 0;  ///< EV_PENDING without QUEUE, which follows from queue_events.
    std::uint32_t queue_events = 0;
    std::uint32_t events_to_lose = 0;  ///< Injection: one bit for each armed Stimulus::lose_next.
    std::uint32_t err_sticky = 0;

    std::uint32_t host_state = 0;
    std::array<std::uint32_t, 2> features_offered{};
    std::array<std::uint32_t, 2> features_negotiated{};
    std::uint32_t link_state = 1;
    std::uint32_t link_rate = 0;
    std::uint32_t host_status = 0;
    // HIF-04
    bool driver_was_reset = false;  ///< Before the first reset request no driver has read `status`.
    bool status_unreported = false;  ///< Changed since the last reset request, without DRIVER_OK.
    std::uint32_t cc_state = 0;
    std::uint32_t cc_seq = 0;
    std::array<std::uint8_t, COMMAND_SIZE> command{};  ///< The control command window.
    std::uint32_t mb_state = 0;
    std::uint32_t queues_enabled = 0;  ///< Q_HOST, one bit for each queue.

    MemoryTable memory;  ///< Where the guest memory is. Its bytes are no part of the state.
    std::array<VirtQueue, 9> queues{};  ///< Every profile has the room of the largest one.
    std::uint64_t fetched = 0;          ///< Chains fetched, which is the number of the next one.
    std::array<std::uint32_t, COUNTERS> counters{};
    std::vector<FencedOperation> fenced;
    std::optional<Transmission> sending;
    std::uint32_t next_sending_pair = 0;  ///< The first one that the wire asks, by DEV-09.

    // What the firmware has read last, for the races R11 and R13.
    std::optional<std::uint32_t> seen_host_state;
    bool reset_since_seen = false;  ///< RESET_REQ was raised after that read.

    /// Packets use the active bank. The other one is the shadow while a transaction is
    /// open, and otherwise the bank of the generation before.
    std::array<Bank, 2> banks{};
    std::uint32_t active_bank = 0;
    bool transaction_open = false;
    std::uint32_t tbl_gen = 0;
    bool old_generation_held = false;  ///< Injection.

    std::uint64_t frames = 0;  ///< Frames sent, which is the number of the next one.
    std::map<Due, Arrival> arrivals;
    std::map<Due, Classification> classifications;
    std::vector<ClassifiedFrame> classified;
    /// Frames that hold each bank. Two are enough for all generations,
    /// because TBL-03 allows no new one while an old one is held.
    std::array<std::uint32_t, 2> holders{};

    std::array<std::uint32_t, RETAINED_SIZE / sizeof(std::uint32_t)> retained{};
};

}  // namespace nic
