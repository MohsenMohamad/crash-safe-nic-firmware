#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

#include "host/checks/spec.hpp"

/// What host, link and hardware can bring about at all, by docs/spec. A record that
/// holds anything else shows a mistake of the test or of the device model, and no
/// firmware can be judged by it.
namespace nic::checks {

/// The smallest and the largest number of bytes in a slot.
struct SlotLimits {
    std::uint32_t smallest = 0;
    std::uint32_t largest = 0;
    [[nodiscard]] constexpr bool allow(std::uint32_t bytes) const {
        return bytes >= smallest && bytes <= largest;
    }
};

/// Class and command (RNG-16), up to the command window.
inline constexpr SlotLimits kCommandBytes{.smallest = 2, .largest = 4096};
/// A header, up to the largest message.
inline constexpr SlotLimits kRequestBytes{.smallest = 20, .largest = 256};
/// Lower rates are unsupported.
inline constexpr std::uint32_t kLowestRateKbit = 1'000'000;

/// CC_STATE and MB_STATE of a full slot that holds this number of bytes.
[[nodiscard]] constexpr std::uint32_t full_slot(std::uint32_t bytes) { return (bytes << 16U) | 1U; }

/// The values that this register can take, if `value` is none of them. `offset`
/// counts from the first register.
[[nodiscard]] std::optional<std::string_view> possible_instead(std::uint32_t offset,
                                                               std::uint32_t value,
                                                               const spec::Numbers& numbers);

}  // namespace nic::checks
