#pragma once

#include <cstdint>

#include "interface/registers.h"

/// Bits, limits and places that more than one file of the device model needs.
namespace nic {

// HOST_STATE.
inline constexpr std::uint32_t RESET_REQ = 1U << 0U;
inline constexpr std::uint32_t DRIVER_OK = 1U << 1U;

// ERR_STICKY.
inline constexpr std::uint32_t COMMAND_MISUSE = 1U << 0U;
inline constexpr std::uint32_t SETTINGS_MISUSE = 1U << 1U;
inline constexpr std::uint32_t RESET_MISUSE = 1U << 2U;
inline constexpr std::uint32_t SLOT_MISUSE = 1U << 3U;

// Frame length on the wire.
inline constexpr std::uint32_t SMALLEST_FRAME = 14;
inline constexpr std::uint32_t LARGEST_FRAME = 1'518;

constexpr std::uint32_t queue_register(std::uint32_t queue, std::uint32_t offset) {
    return REG_QUEUE_BASE + (queue * REG_QUEUE_STRIDE) + offset;
}

}  // namespace nic
