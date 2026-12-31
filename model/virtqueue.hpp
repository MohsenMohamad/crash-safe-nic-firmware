#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include "adapter/split_ring.hpp"
#include "interface/observation.hpp"
#include "interface/testbench.hpp"
#include "model/limiter.hpp"

namespace nic {

/// The codes of Q_STATE.
enum class QueueState : std::uint8_t {
    disabled = 0,
    run = 1,
    stopping = 2,
    aborting = 3,
    halted = 4,
    error = 5,
};

/// The counters of the device interface, by their number `k`. For a drop it is also the
/// number in DROP_BASE + k.
enum class Counter : std::uint8_t {
    rx_received = 0,
    rx_delivered = 1,
    rx_queue = 6,
    rx_no_buffer = 7,
    rx_buffer_size = 8,
    rx_discard = 9,
    rx_ring_error = 10,
    tx_fetched = 11,
    tx_sent = 12,
    tx_length = 13,
    tx_link = 14,
    tx_discard = 15,
};
inline constexpr std::uint32_t COUNTERS = 16;

/// The place of one DMA operation.
struct Operation {
    bool unfinished = false;
    std::uint64_t begin_ns = 0;
    /// When its latency is over. NEVER if it is stuck or does not run.
    std::uint64_t end_ns = NEVER;
};

/// An operation of a chain that FORCE has given up. Its end has no effect (QUE-04).
struct FencedOperation {
    std::uint32_t queue = 0;
    std::uint64_t chain = 0;
    DmaStep step = DmaStep::data;
    std::uint64_t end_ns = NEVER;
};

/// The frame on the wire. It leaves completely, whatever happens to its chain.
struct Transmission {
    std::uint32_t queue = 0;
    std::uint64_t chain = 0;
    std::vector<std::uint8_t> frame;
    std::uint64_t end_ns = 0;
};

/// A frame that the device has received and not finished. It holds its settings bank.
struct ReceivedFrame {
    std::uint64_t number = 0;
    std::uint32_t bank = 0;
};

/// Where a fetched chain is in steps 5 and 6 of its life.
enum class Work : std::uint8_t {
    moving,     ///< The operation **data** or **status** runs.
    read,       ///< The frame or the command is in the device and waits for its turn.
    ready,      ///< The frame waits for the wire.
    executing,  ///< The frame is on the wire, or the command is in the slot.
    done,
};

/// A chain between its fetch and its end.
struct FetchedChain {
    std::uint64_t number = 0;
    // As they were when the chain was fetched (VHU-10).
    Chain memory;
    std::vector<Buffer> writable;
    RingParts ring;
    std::uint64_t used_ring = 0;  ///< Guest address.

    Work work = Work::moving;
    std::array<Operation, 4> operations;  ///< By DmaStep.
    /// The frame without its header, or the first bytes of the command.
    std::vector<std::uint8_t> bytes;
    std::uint32_t frame_bytes = 0;
    std::uint8_t status = 0;
    std::optional<ReceivedFrame> frame;
    std::optional<Counter> outcome;  ///< What rises at the end. Nothing for a command.

    bool returning = false;        ///< Its element and index have started.
    std::uint16_t used_index = 0;  ///< Of its element, once it is returning.
    std::uint32_t written = 0;     ///< The used length.

    [[nodiscard]] Operation& operation(DmaStep step) {
        return operations.at(std::to_underlying(step));
    }
    [[nodiscard]] const Operation& operation(DmaStep step) const {
        return operations.at(std::to_underlying(step));
    }
};

/// A chain that waits for tokens. The device keeps what it has read of the ring.
struct HeldChain {
    CheckedChain chain;
    std::uint32_t frame_bytes = 0;
};

/// One virtqueue, with everything that changes in it.
struct VirtQueue {
    /// As the last set_ring gave it. A queue that never got a ring has size 0 and no chain.
    RingSetup ring;

    QueueState state = QueueState::disabled;
    std::uint32_t error = 0;
    std::uint32_t bytes = 0;  ///< Q_BYTES.
    std::uint16_t next = 0;   ///< The next index to fetch.
    std::uint16_t used = 0;   ///< The index of the next used element.
    bool look_again = false;  ///< A chain has ended, so there may be a place.
    /// Chains given up since the queue entered ABORTING.
    std::uint16_t discarded = 0;
    std::uint32_t unreported = 0;           ///< Used chains that wait for a notification.
    std::uint64_t first_unreported_ns = 0;  ///< When the first of them was used.
    bool timer_expired = false;             ///< Injection: their notification is due now.

    Bucket bucket;
    bool throttled = false;
    std::optional<HeldChain> held;
    /// In the order of their fetch. An empty vector costs nothing to copy.
    std::vector<FetchedChain> chains;

    // What the firmware has read last.
    std::optional<std::uint32_t> seen_state;
    std::optional<std::uint32_t> seen_host;
};

}  // namespace nic
