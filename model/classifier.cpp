#include "model/classifier.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "interface/observation.hpp"
#include "interface/settings.h"
#include "model/settings.hpp"

namespace nic {
namespace {

using Bytes = std::span<const std::uint8_t>;

constexpr std::size_t kShortestFrame = 14;
constexpr std::size_t kLongestFrame = 1518;

// Numbers of the drop reasons in the table of counters.
constexpr std::uint32_t kLengthDrop = DROP_BASE + 2;
constexpr std::uint32_t kLinkDrop = DROP_BASE + 3;
constexpr std::uint32_t kModeDrop = DROP_BASE + 4;
constexpr std::uint32_t kVlanDrop = DROP_BASE + 5;

// RX_MODE.
constexpr std::uint32_t kPromiscuous = 1U << 0U;
constexpr std::uint32_t kAllMulticast = 1U << 1U;
constexpr std::uint32_t kUnicastOverflow = 1U << 2U;
constexpr std::uint32_t kMulticastOverflow = 1U << 3U;

// Hash types.
constexpr std::uint32_t kIpv4 = 1U << 0U;
constexpr std::uint32_t kTcpv4 = 1U << 1U;
constexpr std::uint32_t kUdpv4 = 1U << 2U;
constexpr std::uint32_t kIpv6 = 1U << 3U;
constexpr std::uint32_t kTcpv6 = 1U << 4U;
constexpr std::uint32_t kUdpv6 = 1U << 5U;
constexpr std::uint32_t kAllTypes = 0x3F;

constexpr std::uint32_t kVlanTag = 0x8100;
constexpr std::size_t kTaggedHeader = 18;
constexpr std::uint32_t kIpv4Packet = 0x0800;
constexpr std::uint32_t kIpv6Packet = 0x86DD;
constexpr std::uint8_t kTcp = 6;
constexpr std::uint8_t kUdp = 17;
constexpr std::size_t kPortBytes = 4;
constexpr std::size_t kIpv4Header = 20;  // Without options.
constexpr std::size_t kIpv6Header = 40;

constexpr std::size_t kKeyBytes = 40;
constexpr std::uint32_t kLastTableEntry = 127;
using Key = std::array<std::uint8_t, kKeyBytes>;

constexpr Key kExampleKey{0x6d, 0x5a, 0x56, 0xda, 0x25, 0x5b, 0x0e, 0xc2, 0x41, 0x67,
                          0x25, 0x3d, 0x43, 0xa3, 0x8f, 0xb0, 0xd0, 0xca, 0x2b, 0xcb,
                          0xae, 0x7b, 0x30, 0xb4, 0x77, 0xcb, 0x2d, 0xa3, 0x80, 0x30,
                          0xf2, 0x0c, 0x6a, 0x42, 0xb7, 0x3b, 0xbe, 0xac, 0x01, 0xfa};

/// Two bytes in network order.
std::uint32_t big16(Bytes bytes, std::size_t offset) {
    return (std::uint32_t{bytes[offset]} << 8U) | bytes[offset + 1];
}

// --- Steps 1 to 4: destination address

/// A MAC address in the form of the settings window.
struct Address {
    std::uint32_t low = 0;   ///< Bytes 0 to 3, byte 0 lowest.
    std::uint32_t high = 0;  ///< Bytes 4 and 5.

    bool operator==(const Address&) const = default;
};

constexpr Address kBroadcast{.low = 0xFFFFFFFF, .high = 0xFFFF};
constexpr std::uint32_t kGroupBit = 1;  // Of byte 0.

Address destination(Bytes frame) {
    return {.low = std::uint32_t{frame[0]} | (std::uint32_t{frame[1]} << 8U) |
                   (std::uint32_t{frame[2]} << 16U) | (std::uint32_t{frame[3]} << 24U),
            .high = std::uint32_t{frame[4]} | (std::uint32_t{frame[5]} << 8U)};
}

/// `entries` is the size of the table. It bounds a count that no command allows.
bool in_list(const Address& address, const Bank& bank, std::uint32_t list, std::uint32_t count,
             std::uint32_t entries) {
    for (std::uint32_t entry = 0; entry < std::min(count, entries); ++entry) {
        const std::uint32_t offset = list + (entry * SET_FILTER_STRIDE);
        if (address == Address{.low = bank.word(offset + SET_FILTER_LOW),
                               .high = bank.word(offset + SET_FILTER_HIGH)}) {
            return true;
        }
    }
    return false;
}

/// Steps 3 and 4.
bool passes_filters(const Address& address, const Bank& bank, const Sizes& sizes) {
    const std::uint32_t mode = bank.word(SET_RX_MODE);
    if ((address.low & kGroupBit) != 0) {
        return (mode & (kAllMulticast | kMulticastOverflow)) != 0 ||
               in_list(address, bank, SET_MULTICAST, bank.word(SET_MULTICAST_COUNT),
                       sizes.multicast_entries);
    }
    return (mode & kUnicastOverflow) != 0 ||
           address == Address{.low = bank.word(SET_MAC_LOW), .high = bank.word(SET_MAC_HIGH)} ||
           in_list(address, bank, SET_UNICAST, bank.word(SET_UNICAST_COUNT), sizes.unicast_entries);
}

// --- Step 5: VLAN

/// What the Ethernet header says. Only the first tag is looked past.
struct Ethernet {
    std::optional<std::uint32_t> vlan;
    std::uint32_t type = 0;
    Bytes payload;
};

Ethernet ethernet(Bytes frame) {
    const std::uint32_t type = big16(frame, 12);
    if (type != kVlanTag || frame.size() < kTaggedHeader) {
        return {.vlan = std::nullopt, .type = type, .payload = frame.subspan(kShortestFrame)};
    }
    return {.vlan = big16(frame, 14) & 0xFFFU,
            .type = big16(frame, 16),
            .payload = frame.subspan(kTaggedHeader)};
}

bool in_vlan_filter(std::uint32_t vlan, const Bank& bank) {
    const std::uint32_t word = bank.word(SET_VLAN + (4 * (vlan / 32)));
    return ((word >> (vlan % 32)) & 1U) != 0;
}

// --- Step 6: queue pair

/// The hash types that a frame has, 0 if none, and what they hash.
struct Flow {
    std::uint32_t ip_type = 0;
    std::uint32_t port_type = 0;
    Bytes addresses;
    Bytes ports;
};

std::uint32_t port_type(std::uint8_t protocol, std::uint32_t tcp, std::uint32_t udp) {
    if (protocol == kTcp) {
        return tcp;
    }
    return protocol == kUdp ? udp : 0;
}

Flow ipv4_flow(Bytes payload) {
    if (payload.size() < kIpv4Header || payload[0] >> 4U != 4) {
        return {};
    }
    const std::size_t header = std::size_t{4} * (payload[0] & 0xFU);
    const std::size_t total_length = big16(payload, 2);
    if (header < kIpv4Header || total_length < header || payload.size() < header) {
        return {};
    }
    Flow flow{.ip_type = kIpv4, .port_type = 0, .addresses = payload.subspan(12, 8), .ports = {}};
    const bool fragment = (big16(payload, 6) & 0x3FFFU) != 0;  // More fragments, or an offset.
    if (!fragment && std::min(payload.size(), total_length) >= header + kPortBytes) {
        flow.port_type = port_type(payload[9], kTcpv4, kUdpv4);
        flow.ports = payload.subspan(header, kPortBytes);
    }
    return flow;
}

Flow ipv6_flow(Bytes payload) {
    if (payload.size() < kIpv6Header || payload[0] >> 4U != 6) {
        return {};
    }
    Flow flow{.ip_type = kIpv6, .port_type = 0, .addresses = payload.subspan(8, 32), .ports = {}};
    const std::size_t packet = kIpv6Header + big16(payload, 4);
    if (std::min(payload.size(), packet) >= kIpv6Header + kPortBytes) {
        flow.port_type = port_type(payload[6], kTcpv6, kUdpv6);
        flow.ports = payload.subspan(kIpv6Header, kPortBytes);
    }
    return flow;
}

Flow flow_of(const Ethernet& frame) {
    switch (frame.type) {
        case kIpv4Packet:
            return ipv4_flow(frame.payload);
        case kIpv6Packet:
            return ipv6_flow(frame.payload);
        default:
            return {};
    }
}

/// The Toeplitz hash of one input in two parts, at most 36 bytes together. Each set bit of
/// the input adds the 32 bits of the key that start at its position.
class Toeplitz {
  public:
    explicit Toeplitz(const Key& key) : key_{key} {
        for (std::size_t i = 0; i < sizeof window_; ++i) {
            window_ = (window_ << 8U) | key_.at(i);
        }
    }

    void add(Bytes input) {
        for (const std::uint8_t byte : input) {
            for (std::uint32_t mask = 0x80; mask != 0; mask >>= 1U) {
                if ((byte & mask) != 0) {
                    hash_ ^= static_cast<std::uint32_t>(window_ >> 32U);
                }
                window_ <<= 1U;
            }
            window_ |= next_ < key_.size() ? key_.at(next_) : 0U;
            ++next_;
        }
    }

    [[nodiscard]] std::uint32_t hash() const { return hash_; }

  private:
    Key key_;
    std::uint64_t window_ = 0;  ///< The key from the current position on, in the upper half.
    std::size_t next_ = sizeof window_;
    std::uint32_t hash_ = 0;
};

/// CTL-23. Nothing if the frame has no enabled type.
std::optional<std::uint32_t> flow_hash(const Flow& flow, std::uint32_t enabled, const Key& key) {
    const bool with_ports = (flow.port_type & enabled) != 0;
    if (!with_ports && (flow.ip_type & enabled) == 0) {
        return std::nullopt;
    }
    Toeplitz toeplitz{key};
    toeplitz.add(flow.addresses);
    if (with_ports) {
        toeplitz.add(flow.ports);
    }
    return toeplitz.hash();
}

std::uint32_t queue_pair(const Flow& flow, const Bank& bank) {
    const std::uint32_t rss = bank.word(SET_RSS);
    if ((rss & 1U) == 0) {
        const std::optional<std::uint32_t> hash = flow_hash(flow, kAllTypes, kExampleKey);
        const std::uint32_t pairs = bank.word(SET_PAIRS);
        return hash && pairs != 0 ? *hash % pairs : 0;  // No command stores 0 pairs.
    }
    Key key{};
    for (std::uint32_t i = 0; i < kKeyBytes; ++i) {
        key.at(i) = bank.byte(SET_RSS_KEY + i);
    }
    const std::optional<std::uint32_t> hash = flow_hash(flow, bank.word(SET_HASH_TYPES), key);
    if (!hash) {
        return rss >> 16U;
    }
    // No command stores a mask above the last entry.
    const std::uint32_t mask = (rss >> 8U) & kLastTableEntry;
    return bank.byte(SET_RSS_TABLE + (*hash & mask));
}

}  // namespace

std::uint32_t classify(Bytes frame, const Bank& bank, const Sizes& sizes, Conditions conditions) {
    if (frame.size() < kShortestFrame || frame.size() > kLongestFrame) {
        return kLengthDrop;
    }
    if (!conditions.link_up) {
        return kLinkDrop;
    }
    const Ethernet header = ethernet(frame);
    if ((bank.word(SET_RX_MODE) & kPromiscuous) == 0) {
        const Address address = destination(frame);
        if (address != kBroadcast && !passes_filters(address, bank, sizes)) {
            return kModeDrop;
        }
        if (conditions.vlan_negotiated && header.vlan && !in_vlan_filter(*header.vlan, bank)) {
            return kVlanDrop;
        }
    }
    return queue_pair(flow_of(header), bank);
}

}  // namespace nic
