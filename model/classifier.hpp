#pragma once

#include <cstdint>
#include <span>

#include "model/settings.hpp"

namespace nic {

/// What decides about a frame besides the settings, at the start of its classification.
struct Conditions {
    bool link_up = false;
    bool vlan_negotiated = false;  ///< CTRL_VLAN in FEAT_DRIVER.
};

/// Receive classification of docs/spec/host-interface.md: the queue pair of the frame, or
/// DROP_BASE + k. Settings that no command allows give some result and stay inside the bank.
[[nodiscard]] std::uint32_t classify(std::span<const std::uint8_t> frame, const Bank& bank,
                                     const Sizes& sizes, Conditions conditions);

}  // namespace nic
