#include "host/reference/classifier.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iterator>
#include <optional>
#include <span>
#include <vector>

#include "host/reference/settings.hpp"

namespace nic::reference {

const Key kExampleKey = {0x6D, 0x5A, 0x56, 0xDA, 0x25, 0x5B, 0x0E, 0xC2, 0x41, 0x67,
                         0x25, 0x3D, 0x43, 0xA3, 0x8F, 0xB0, 0xD0, 0xCA, 0x2B, 0xCB,
                         0xAE, 0x7B, 0x30, 0xB4, 0x77, 0xCB, 0x2D, 0xA3, 0x80, 0x30,
                         0xF2, 0x0C, 0x6A, 0x42, 0xB7, 0x3B, 0xBE, 0xAC, 0x01, 0xFA};

namespace {

using Bytes = std::span<const std::uint8_t>;

constexpr std::size_t kShortest = 14;
constexpr std::size_t kLongest = 1518;
constexpr std::size_t kShortestTagged = 18;
constexpr std::size_t kTypeOffset = 12;
constexpr std::size_t kTagBytes = 4;
constexpr std::uint32_t kTagType = 0x8100;
constexpr std::size_t kPortBytes = 4;

/// Numbers in a packet have the highest byte first.
std::uint32_t word16(Bytes bytes, std::size_t offset) {
    return (std::uint32_t{bytes[offset]} << 8U) | bytes[offset + 1];
}

bool is_tagged(Bytes frame) {
    return frame.size() >= kShortestTagged && word16(frame, kTypeOffset) == kTagType;
}

/// Where the parts of an IP packet are.
struct Packet {
    HashType ip = HashType::ipv4;
    HashType tcp = HashType::tcpv4;
    HashType udp = HashType::udpv4;
    std::size_t addresses = 0;
    std::size_t address_bytes = 0;
    std::uint32_t protocol = 0;
    std::size_t header_bytes = 0;
    std::size_t bytes = 0;
    bool fragment = false;
};

std::optional<Packet> ipv4_packet(Bytes packet) {
    constexpr std::size_t kSmallest = 20;
    if (packet.size() < kSmallest || packet[0] >> 4U != 4) {
        return std::nullopt;
    }
    const std::size_t header = std::size_t{4} * (packet[0] & 0xFU);
    const std::size_t total = word16(packet, 2);
    if (header < kSmallest || total < header || packet.size() < header) {
        return std::nullopt;
    }
    // More fragments, or an offset.
    const bool fragment = (word16(packet, 6) & 0x3FFFU) != 0;
    return Packet{.addresses = 12,
                  .address_bytes = 8,
                  .protocol = packet[9],
                  .header_bytes = header,
                  .bytes = std::min(total, packet.size()),
                  .fragment = fragment};
}

std::optional<Packet> ipv6_packet(Bytes packet) {
    constexpr std::size_t kHeader = 40;
    if (packet.size() < kHeader || packet[0] >> 4U != 6) {
        return std::nullopt;
    }
    return Packet{.ip = HashType::ipv6,
                  .tcp = HashType::tcpv6,
                  .udp = HashType::udpv6,
                  .addresses = 8,
                  .address_bytes = 32,
                  .protocol = packet[6],
                  .header_bytes = kHeader,
                  .bytes = std::min(kHeader + word16(packet, 4), packet.size())};
}

bool address_accepted(Bytes frame, const Settings& settings) {
    const Bytes destination = frame.first(Address{}.size());
    const auto equals = [&](const Address& address) {
        return std::ranges::equal(address, destination);
    };
    if (std::ranges::all_of(destination, [](std::uint8_t byte) { return byte == 0xFF; }) ||
        settings.promiscuous) {
        return true;
    }
    if ((destination[0] & 1U) == 0) {
        return equals(settings.mac) || settings.unicast_overflow ||
               std::ranges::any_of(settings.unicast, equals);
    }
    return settings.all_multicast || settings.multicast_overflow ||
           std::ranges::any_of(settings.multicast, equals);
}

Outcome select_pair(Bytes frame, const Settings& settings) {
    const std::vector<HashInput> inputs = hash_inputs(frame);
    if (!settings.rss) {
        if (inputs.empty()) {
            return {.drop = {}, .pair = 0, .reason = "RSS off, no hash type"};
        }
        const std::uint32_t hash = toeplitz(kExampleKey, inputs.front().bytes);
        return {.drop = {},
                .pair = hash % settings.pairs,
                .reason = std::format("RSS off, hash {:#010x} of {} pairs", hash, settings.pairs)};
    }
    const Rss& rss = *settings.rss;
    const auto found = std::ranges::find_if(
        inputs, [&](const HashInput& input) { return rss.types.contains(input.type); });
    if (found == inputs.end()) {
        return {.drop = {}, .pair = rss.unclassified, .reason = "RSS on, no enabled hash type"};
    }
    const std::uint32_t hash = toeplitz(rss.key, found->bytes);
    // The size is a power of two, so this is the mask of the command.
    const std::size_t index = hash % rss.table.size();
    return {.drop = {},
            .pair = rss.table.at(index),
            .reason = std::format("RSS on, hash {:#010x}, entry {}", hash, index)};
}

}  // namespace

std::uint32_t toeplitz(const Key& key, Bytes input) {
    // The window holds the 32 key bits that belong to the present input bit.
    std::uint64_t window = 0;
    for (std::size_t i = 0; i < 4; ++i) {
        window = (window << 8U) | key.at(i);
    }
    std::uint32_t hash = 0;
    for (std::size_t i = 0; i < input.size(); ++i) {
        window = (window << 8U) | (i + 4 < key.size() ? key.at(i + 4) : 0U);
        for (std::uint32_t bit = 0; bit < 8; ++bit) {
            if ((input[i] & (0x80U >> bit)) != 0) {
                hash ^= static_cast<std::uint32_t>(window >> (8U - bit));
            }
        }
    }
    return hash;
}

std::vector<HashInput> hash_inputs(Bytes frame) {
    const std::size_t type_offset = kTypeOffset + (is_tagged(frame) ? kTagBytes : 0);
    const std::uint32_t type = word16(frame, type_offset);
    const Bytes payload = frame.subspan(type_offset + 2);
    std::optional<Packet> packet;
    if (type == 0x0800) {
        packet = ipv4_packet(payload);
    } else if (type == 0x86DD) {
        packet = ipv6_packet(payload);
    }
    if (!packet) {
        return {};
    }
    std::vector<HashInput> inputs;
    const Bytes addresses = payload.subspan(packet->addresses, packet->address_bytes);
    const bool ports = (packet->protocol == 6 || packet->protocol == 17) && !packet->fragment &&
                       packet->bytes >= packet->header_bytes + kPortBytes;
    if (ports) {
        HashInput input{.type = packet->protocol == 6 ? packet->tcp : packet->udp,
                        .bytes = {addresses.begin(), addresses.end()}};
        std::ranges::copy(payload.subspan(packet->header_bytes, kPortBytes),
                          std::back_inserter(input.bytes));
        inputs.push_back(input);
    }
    inputs.push_back({.type = packet->ip, .bytes = {addresses.begin(), addresses.end()}});
    return inputs;
}

Outcome classify(Bytes frame, const Conditions& conditions, const Settings& settings) {
    if (frame.size() < kShortest || frame.size() > kLongest) {
        return {.drop = Drop::length, .reason = std::format("{} bytes", frame.size())};
    }
    if (!conditions.link_up) {
        return {.drop = Drop::link, .reason = "link down"};
    }
    if (!address_accepted(frame, settings)) {
        return {.drop = Drop::mode, .reason = "address not accepted"};
    }
    if (conditions.vlan_filter && !settings.promiscuous && is_tagged(frame)) {
        const std::uint32_t identifier = word16(frame, kTypeOffset + 2) & 0xFFFU;
        if (!settings.vlans.contains(identifier)) {
            return {.drop = Drop::vlan, .reason = std::format("VLAN {}", identifier)};
        }
    }
    return select_pair(frame, settings);
}

}  // namespace nic::reference
