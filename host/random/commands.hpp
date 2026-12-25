#pragma once

#include <cstdint>
#include <optional>
#include <vector>

#include "host/random/operation.hpp"
#include "host/random/random.hpp"
#include "host/reference/command.hpp"
#include "host/reference/settings.hpp"

/// The bytes of control commands, from docs/spec/host-interface.md. The command and its
/// fault are chosen first, because random bytes almost never have one fault only.
namespace nic::random {

/// A command with no fault or with exactly one.
struct CommandChoice {
    reference::Kind kind = reference::Kind::promisc;
    std::optional<reference::Fault> fault;
    bool operator==(const CommandChoice&) const = default;
};

/// Every choice that these features allow. A command whose feature is missing has that
/// fault, so no other one can be its only one.
[[nodiscard]] std::vector<CommandChoice> command_choices(std::uint64_t features);

/// How many addresses a MAC_TABLE_SET has. Drawn if left out.
struct ListSizes {
    std::uint32_t unicast = 0;
    std::uint32_t multicast = 0;
};

/// The bytes for one choice. They are right by the way they are built. The reference model
/// is not asked, because a command on which the two disagree must reach the card and the
/// checks. `settings` are those that hold, for values that touch them.
[[nodiscard]] ByteString command_bytes(Random& random, const CommandChoice& choice,
                                       const reference::Settings& settings,
                                       const reference::Limits& limits,
                                       std::optional<ListSizes> sizes = std::nullopt);

/// Bytes without a plan. They have any number of faults.
[[nodiscard]] ByteString wild_command(Random& random);

/// Addresses that commands and frames share, so that they meet.
[[nodiscard]] reference::Address unicast_address(Random& random);
[[nodiscard]] reference::Address multicast_address(Random& random);
[[nodiscard]] std::uint32_t vlan_identifier(Random& random);

}  // namespace nic::random
