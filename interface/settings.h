#pragma once

/* Where things are in the settings bank window and the control command window of
 * docs/spec/device-interface.md. As in interface/registers.h there are places
 * only: values, limits and command codes come from the specification. */

#include <stdint.h>

// NOLINTBEGIN(cppcoreguidelines-use-enum-class, performance-enum-size)
// C has no enum class, and every address and offset has the type of an access.

enum : uint32_t {
    SETTINGS_BASE = 0x40001000,
    COMMAND_BASE = 0x40010000,
    COMMAND_SIZE = 0x1000,
};

/* Offsets from SETTINGS_BASE. */
enum : uint32_t {
    SET_RX_MODE = 0x000,
    SET_PAIRS = 0x004,
    SET_MAC_LOW = 0x008,
    SET_MAC_HIGH = 0x00C,
    SET_UNICAST_COUNT = 0x010,
    SET_MULTICAST_COUNT = 0x014,
    SET_RSS = 0x018,
    SET_HASH_TYPES = 0x01C,
    SET_RSS_KEY = 0x020,
    SET_COALESCING = 0x060, /* one pair of words for each virtqueue below 2P */
    SET_RSS_TABLE = 0x100,
    SET_VLAN = 0x200,
    SET_UNICAST = 0x400,
    SET_MULTICAST = 0x480,
};

/* Offsets from SET_COALESCING + q * SET_COALESCING_STRIDE. */
enum : uint32_t {
    SET_COALESCING_STRIDE = 0x8,
    SET_MAX_PACKETS = 0x0,
    SET_MAX_USECS = 0x4,
};

/* Offsets from SET_UNICAST or SET_MULTICAST + entry * SET_FILTER_STRIDE. */
enum : uint32_t {
    SET_FILTER_STRIDE = 0x8,
    SET_FILTER_LOW = 0x0,
    SET_FILTER_HIGH = 0x4,
};

// NOLINTEND(cppcoreguidelines-use-enum-class, performance-enum-size)
