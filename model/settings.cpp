#include "model/settings.hpp"

#include <cstdint>
#include <optional>

#include "interface/settings.h"

namespace nic {
namespace {

constexpr std::uint32_t kAllBits = 0xFFFFFFFF;
constexpr std::uint32_t kRxModeBits = 0xF;
constexpr std::uint32_t kRssBits = 0xFFFFFF01;      // On, mask, unclassified queue pair.
constexpr std::uint32_t kAddressHighBits = 0xFFFF;  // Bytes 4 and 5 of a MAC address.

constexpr std::uint32_t kKeyBytes = 40;
constexpr std::uint32_t kTableBytes = 128;
constexpr std::uint32_t kVlanBytes = 4096 / 8;

// 02:4e:49:43:00:01, byte 0 lowest.
constexpr std::uint32_t kFactoryMacLow = 0x43494E02;
constexpr std::uint32_t kFactoryMacHigh = 0x0100;

}  // namespace

std::optional<std::uint32_t> stored_bits(std::uint32_t offset, const Sizes& sizes) {
    switch (offset) {
        case SET_RX_MODE:
            return kRxModeBits;
        case SET_RSS:
            return kRssBits;
        case SET_MAC_HIGH:
            return kAddressHighBits;
        case SET_PAIRS:
        case SET_MAC_LOW:
        case SET_UNICAST_COUNT:
        case SET_MULTICAST_COUNT:
        case SET_HASH_TYPES:
            return kAllBits;
        default:
            break;
    }
    const auto within = [offset](std::uint32_t base, std::uint32_t bytes) {
        return offset >= base && offset - base < bytes;
    };
    if (within(SET_RSS_KEY, kKeyBytes) ||
        within(SET_COALESCING, 2 * sizes.pairs * SET_COALESCING_STRIDE) ||
        within(SET_RSS_TABLE, kTableBytes) || within(SET_VLAN, kVlanBytes)) {
        return kAllBits;
    }
    if (within(SET_UNICAST, sizes.unicast_entries * SET_FILTER_STRIDE) ||
        within(SET_MULTICAST, sizes.multicast_entries * SET_FILTER_STRIDE)) {
        return offset % SET_FILTER_STRIDE == SET_FILTER_LOW ? kAllBits : kAddressHighBits;
    }
    return std::nullopt;
}

Bank factory_settings() {
    Bank bank;
    bank.word(SET_PAIRS) = 1;
    bank.word(SET_MAC_LOW) = kFactoryMacLow;
    bank.word(SET_MAC_HIGH) = kFactoryMacHigh;
    return bank;
}

Bank reset_settings(const Bank& bank) {
    Bank reset = factory_settings();
    reset.word(SET_MAC_LOW) = bank.word(SET_MAC_LOW);
    reset.word(SET_MAC_HIGH) = bank.word(SET_MAC_HIGH);
    return reset;
}

}  // namespace nic
