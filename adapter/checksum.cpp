#include "adapter/checksum.hpp"

#include <cstddef>
#include <cstdint>
#include <span>

namespace nic {

std::uint16_t internet_checksum(std::span<const std::uint8_t> bytes) {
    std::uint64_t sum = 0;
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        // RFC 1071 pads an odd length with a zero byte at the end.
        const bool high_byte = i % 2 == 0;
        sum += high_byte ? std::uint64_t{bytes[i]} << 8U : bytes[i];
    }
    while (sum > 0xFFFF) {
        sum = (sum & 0xFFFFU) + (sum >> 16U);
    }
    return static_cast<std::uint16_t>(~sum & 0xFFFFU);
}

}  // namespace nic
