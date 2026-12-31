#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace nic::explore {

/// Something that the host may do. Each one uses up a part of the limit of a path.
struct HostChange {
    enum class Kind : std::uint8_t {
        command,  ///< The driver offers `command`.
        reset,    ///< The driver resets the card.
        start,    ///< It sets all queues up again after a reset.
        stop,     ///< The host disables `queue`.
        enable,   ///< The host enables it again.
    };
    std::string name;
    Kind kind = Kind::command;
    std::vector<std::uint8_t> command;
    std::uint8_t queue = 0;
};

/// One run: a reduced system and its limits.
struct Plan {
    std::string name;
    std::vector<std::uint32_t> queues;  ///< With the control queue. The first one receives.
    std::vector<HostChange> prefix;     ///< Executed before the search starts.
    std::vector<HostChange> changes;
    std::uint32_t most_changes = 3;   ///< Per path.
    std::uint32_t most_losses = 0;    ///< Per path.
    std::uint32_t most_ages = 0;      ///< How often per path DMA sticks for more than 20 ms.
    std::uint32_t most_commands = 1;  ///< Offered and not returned.
    // A limit for all queues together would let an event of one queue allow one in another.
    // relevant.hpp takes them for independent.
    std::uint32_t most_received = 2;  ///< Chains in flight in the queue that receives.
    std::uint32_t most_sent = 2;      ///< The same for a queue that sends.
};

[[nodiscard]] const std::vector<Plan>& plans();
/// Nothing for an unknown name.
[[nodiscard]] const Plan* find_plan(std::string_view name);

}  // namespace nic::explore
