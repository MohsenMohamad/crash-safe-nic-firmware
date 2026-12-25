#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "host/reference/settings.hpp"

/// The outcome of a received frame, from docs/spec/host-interface.md, Receive
/// classification, and the first rows of the drop table of docs/spec/behavior.md.
namespace nic::reference {

/// The Toeplitz hash of RSS.
[[nodiscard]] std::uint32_t toeplitz(const Key& key, std::span<const std::uint8_t> input);

/// The key of the RSS example that Microsoft publishes. Without RSS it is the fixed key.
extern const Key kExampleKey;

/// Numbered like the counters of docs/spec/device-interface.md.
enum class Drop : std::uint8_t { length = 2, link = 3, mode = 4, vlan = 5 };

/// What holds at the start of the classification.
struct Conditions {
    bool link_up = true;
    bool vlan_filter = true;  ///< CTRL_VLAN is negotiated.
};

struct Outcome {
    std::optional<Drop> drop;
    std::uint32_t pair = 0;  ///< Without a drop.
    std::string reason;      ///< For a report.
};
[[nodiscard]] Outcome classify(std::span<const std::uint8_t> frame, const Conditions& conditions,
                               const Settings& settings);

/// The hash types that a frame has, the preferred one first, each with its input.
struct HashInput {
    HashType type = HashType::ipv4;
    std::vector<std::uint8_t> bytes;
};
[[nodiscard]] std::vector<HashInput> hash_inputs(std::span<const std::uint8_t> frame);

}  // namespace nic::reference
