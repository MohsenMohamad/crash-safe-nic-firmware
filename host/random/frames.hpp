#pragma once

#include <cstdint>

#include "host/random/operation.hpp"
#include "host/random/random.hpp"
#include "host/reference/settings.hpp"

/// The bytes of received frames, from docs/spec/host-interface.md, Receive classification.
namespace nic::random {

/// What a frame is meant to run into. The settings can change until it arrives, so this
/// is an aim and no prediction.
enum class Aim : std::uint8_t { length, mode, vlan, accept };

[[nodiscard]] ByteString frame_bytes(Random& random, Aim aim, const reference::Settings& settings);

}  // namespace nic::random
