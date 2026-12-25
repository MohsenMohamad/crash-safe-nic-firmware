#pragma once

#include <array>
#include <cstdint>
#include <optional>

#include "interface/settings.h"

namespace nic {

/// The sizes that a profile fixes.
struct Sizes {
    std::uint32_t pairs = 0;
    std::uint32_t unicast_entries = 0;
    std::uint32_t multicast_entries = 0;
};

/// The listed words of the window end behind 32 multicast entries.
inline constexpr std::uint32_t kBankBytes = SET_MULTICAST + (32 * SET_FILTER_STRIDE);

/// One settings bank, held as the words of its window. So whatever the firmware stores
/// can be read back, also a value that no command allows. Every profile has the room of
/// the largest one, and the words that it does not list stay 0.
struct Bank {
    std::array<std::uint32_t, kBankBytes / sizeof(std::uint32_t)> words{};

    [[nodiscard]] std::uint32_t word(std::uint32_t offset) const {
        return words.at(offset / sizeof(std::uint32_t));
    }
    /// Of the byte arrays, with byte 0 lowest in its word.
    [[nodiscard]] std::uint8_t byte(std::uint32_t offset) const {
        return static_cast<std::uint8_t>(word(offset) >> (8 * (offset % sizeof(std::uint32_t))));
    }
    [[nodiscard]] std::uint32_t& word(std::uint32_t offset) {
        return words.at(offset / sizeof(std::uint32_t));
    }
};

/// The bits that a word of the window stores. The others are reserved. Nothing if the
/// window of this profile does not list the offset, which is a multiple of 4.
[[nodiscard]] std::optional<std::uint32_t> stored_bits(std::uint32_t offset, const Sizes& sizes);

/// The bank at power-on: the reset values and the factory MAC address.
[[nodiscard]] Bank factory_settings();

/// DEFAULTS: the reset values, with the MAC address of `bank`.
[[nodiscard]] Bank reset_settings(const Bank& bank);

}  // namespace nic
