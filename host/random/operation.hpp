#pragma once

#include <cstdint>
#include <optional>
#include <string_view>
#include <variant>
#include <vector>

#include "interface/testbench.hpp"

/// What the random host does, as plain values: they are drawn, played, stored in a replay
/// file and shrunk.
namespace nic::random {

using ByteString = std::vector<std::uint8_t>;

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

using Action = std::variant<SendCommand, SendFrame, SetLink, ReadConfig, RaiseEvent, RaiseQueue,
                            LoseNext, HoldGeneration, Wait>;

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

/// How an episode begins: with a power-on, the start sequence and DRIVER_OK.
struct Beginning {
    std::uint64_t features = 0;
    std::uint32_t time_us = 0;
    std::uint32_t tbl_gen = 0;
    std::uint32_t cc_seq = 0;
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
