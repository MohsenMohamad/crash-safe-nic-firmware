#pragma once

#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "interface/observation.hpp"
#include "interface/testbench.hpp"

/// What the random host does, as plain values: they are drawn, played, stored in a replay
/// file and shrunk.
namespace nic::random {

using ByteString = std::vector<std::uint8_t>;

/// What a card has. Each value includes the ones before it.
enum class Scope : std::uint8_t {
    settings,    ///< Stage 2. A command goes into the slot, and no queue is enabled.
    queues,      ///< Part 2 of stage 3: queues that stop, reset and recover.
    coalescing,  ///< Part 3: one notification for several chains.
};
/// The last part of stage 3 that such a card has, 0 for none.
[[nodiscard]] constexpr std::uint32_t part_of(Scope scope) {
    return scope == Scope::settings ? 0 : 1 + std::to_underlying(scope);
}

/// Waits until the slot is empty, and then fills it.
struct SendCommand {
    ByteString bytes;
    bool operator==(const SendCommand&) const = default;
};
struct SendFrame {
    ByteString bytes;
    std::uint64_t delay_ns = 0;  ///< From now until its arrival.
    std::uint64_t classify_ns = 0;
    bool operator==(const SendFrame&) const = default;
};
struct SetLink {
    bool up = true;
    std::uint32_t rate_kbit = 0;
    bool operator==(const SetLink&) const = default;
};
struct ReadConfig {
    bool operator==(const ReadConfig&) const = default;
};
struct RaiseEvent {
    std::uint32_t event = 0;
    bool operator==(const RaiseEvent&) const = default;
};
struct RaiseQueue {
    std::uint32_t queue = 0;
    bool operator==(const RaiseQueue&) const = default;
};
struct LoseNext {
    std::uint32_t event = 0;
    bool operator==(const LoseNext&) const = default;
};
/// Holds an old generation from now on, or no longer.
struct HoldGeneration {
    bool on = false;
    bool operator==(const HoldGeneration&) const = default;
};
/// A clock step: only time passes.
struct Wait {
    bool operator==(const Wait&) const = default;
};

// The rest belongs to a card with queues. An operation that a legal driver could not do now
// does nothing, so an episode stays legal when others are removed from it.

/// One descriptor of a chain.
struct Piece {
    std::uint32_t size = 0;
    bool writable = false;
    bool operator==(const Piece&) const = default;
};
/// Offers equal chains, as many as there are descriptors for.
struct OfferChains {
    std::uint32_t queue = 0;
    std::uint32_t copies = 1;
    /// 0, or the cause code that the last chain deserves. Then the queue gets no more chains
    /// until it is repaired or reset.
    std::uint32_t cause = 0;
    /// Which descriptor is damaged, and how. Every value is possible.
    std::uint32_t variant = 0;
    bool kick = true;  ///< The doorbell follows at once.
    std::vector<Piece> pieces;
    /// The first bytes that the device reads. Behind them comes a pattern.
    ByteString bytes;
    bool operator==(const OfferChains&) const = default;
};
struct RingDoorbell {
    std::uint32_t queue = 0;
    bool operator==(const RingDoorbell&) const = default;
};
/// Bit 0 of `avail.flags`: the driver wants no notifications.
struct SetQuiet {
    std::uint32_t queue = 0;
    bool on = false;
    bool operator==(const SetQuiet&) const = default;
};
struct SetEnable {
    std::uint32_t queue = 0;
    bool on = false;
    /// Undoes the damage of the ring first, if the queue is at rest.
    bool repair = false;
    bool operator==(const SetEnable&) const = default;
};
struct RequestReset {
    bool operator==(const RequestReset&) const = default;
};
/// Waits for the end of the reset, and then starts as after a power-on, with empty rings.
struct BringUp {
    std::uint64_t features = 0;
    std::uint32_t left_off = 0;  ///< One bit for each queue that is not enabled.
    bool operator==(const BringUp&) const = default;
};
/// This operation of the device will not end by itself, unless another one is stuck when it
/// starts.
struct Stick {
    std::uint64_t chain = 0;
    DmaStep step = DmaStep::data;
    bool operator==(const Stick&) const = default;
};
/// Ends this operation now, if it is under way.
struct FinishDma {
    std::uint64_t chain = 0;
    DmaStep step = DmaStep::data;
    bool operator==(const FinishDma&) const = default;
};

/// The coalescing timer of the queue is due now, if it runs.
struct ExpireCoalescing {
    std::uint32_t queue = 0;
    bool operator==(const ExpireCoalescing&) const = default;
};

using Action = std::variant<SendCommand, SendFrame, SetLink, ReadConfig, RaiseEvent, RaiseQueue,
                            LoseNext, HoldGeneration, Wait, OfferChains, RingDoorbell, SetQuiet,
                            SetEnable, RequestReset, BringUp, Stick, FinishDma, ExpireCoalescing>;

/// Whether an operation is possible on such a card. With queues a command is a chain, and
/// without them the operations from OfferChains on do not exist.
[[nodiscard]] inline bool fits(const Action& action, Scope scope) {
    if (std::holds_alternative<ExpireCoalescing>(action)) {
        return scope >= Scope::coalescing;
    }
    const bool of_queues = action.index() >= Action{OfferChains{}}.index();
    return scope >= Scope::queues ? !std::holds_alternative<SendCommand>(action) : !of_queues;
}

/// The decision of the schedule: the action comes directly before or after this access of
/// the firmware. Accesses count from 1 with the start of the operation, so the decision
/// stays the same if another operation is removed.
struct Place {
    std::uint32_t access = 1;
    bool after = false;
    bool operator==(const Place&) const = default;
};

struct Operation {
    std::uint64_t id = 0;
    Action action;
    /// Without a place the action comes at the start, between two passes. If the firmware
    /// makes fewer accesses in `run_ns`, it comes at their end.
    std::optional<Place> place;
    /// How long the card runs before the next operation.
    std::uint64_t run_ns = 0;
    bool operator==(const Operation&) const = default;
};

/// What a card with queues needs besides.
struct RingPlan {
    std::uint32_t entries = 256;  ///< Of each ring. A power of two.
    std::uint32_t base = 0;       ///< The first index, below 2^16.
    /// Gives each DMA operation its latency, by the number of the chain and the step. 0
    /// stands for 1 us each.
    std::uint32_t latencies = 0;
    bool operator==(const RingPlan&) const = default;
};

/// How an episode begins: with a power-on, the start sequence and DRIVER_OK.
struct Beginning {
    std::uint64_t features = 0;
    std::uint32_t time_us = 0;
    std::uint32_t tbl_gen = 0;
    std::uint32_t cc_seq = 0;
    /// Without it no queue is enabled, and commands go into the slot, as in stage 2.
    std::optional<RingPlan> rings = std::nullopt;
    bool operator==(const Beginning&) const = default;
};

struct Episode {
    Beginning beginning;
    std::vector<Operation> operations;
    bool operator==(const Episode&) const = default;
};

[[nodiscard]] constexpr std::string_view name(Profile profile) {
    return profile == Profile::small ? "small" : "primary";
}

}  // namespace nic::random
