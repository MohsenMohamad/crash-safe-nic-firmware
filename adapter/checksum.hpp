#pragma once

#include <cstdint>
#include <span>

namespace nic {

/// The Internet checksum of RFC 1071 over bytes in network order. The result is
/// a number: its high byte goes on the wire first.
[[nodiscard]] std::uint16_t internet_checksum(std::span<const std::uint8_t> bytes);

}  // namespace nic
