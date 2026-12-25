#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace nic {

using Frame = std::vector<std::uint8_t>;

constexpr std::array<std::uint8_t, 6> kFactoryMac{0x02, 0x4E, 0x49, 0x43, 0x00, 0x01};

inline void append16(Frame& frame, std::uint32_t value) {
    frame.push_back(static_cast<std::uint8_t>(value >> 8U));
    frame.push_back(static_cast<std::uint8_t>(value));
}

inline Frame joined(Frame first, const Frame& second) {
    first.insert(first.end(), second.begin(), second.end());
    return first;
}

/// Ethernet header, with a tag if `tag` is there. Its low 12 bits are the identifier.
inline Frame ethernet(std::uint32_t type, const Frame& payload = {},
                      std::optional<std::uint32_t> tag = std::nullopt,
                      const std::array<std::uint8_t, 6>& destination = kFactoryMac) {
    Frame frame{destination.begin(), destination.end()};
    constexpr std::array<std::uint8_t, 6> kSource{0x02, 0, 0, 0, 0, 0x99};
    for (const std::uint8_t byte : kSource) {
        frame.push_back(byte);
    }
    if (tag) {
        append16(frame, 0x8100);
        append16(frame, *tag);
    }
    append16(frame, type);
    return joined(std::move(frame), payload);
}

inline Frame to_address(const std::array<std::uint8_t, 6>& destination, std::size_t size = 60) {
    Frame frame = ethernet(0x88B5, {}, std::nullopt, destination);  // A type for experiments.
    frame.resize(size);
    return frame;
}

/// An IPv4 packet that is well formed unless a field is changed. The specification's hash
/// check gives the addresses and ports.
struct Ipv4 {
    std::uint32_t version = 4;
    std::uint32_t header_words = 5;
    std::uint32_t total_length = 28;
    std::uint32_t flags_and_offset = 0;
    std::uint8_t protocol = 6;
    std::array<std::uint8_t, 8> addresses{66, 9, 149, 187, 161, 142, 100, 80};
    std::uint32_t source_port = 2794;
    std::uint32_t destination_port = 1766;
    std::size_t bytes = 28;  ///< That follow the type field.

    [[nodiscard]] Frame packet() const {
        Frame packet;
        packet.push_back(static_cast<std::uint8_t>((version << 4U) | header_words));
        packet.push_back(0);
        append16(packet, total_length);
        append16(packet, 0x1234);
        append16(packet, flags_and_offset);
        packet.push_back(64);
        packet.push_back(protocol);
        append16(packet, 0xBEEF);  // Checksums are not examined.
        packet.insert(packet.end(), addresses.begin(), addresses.end());
        packet.resize(std::size_t{4} * header_words, 0x01);  // Options.
        packet.resize(std::max<std::size_t>(packet.size(), 20));
        append16(packet, source_port);
        append16(packet, destination_port);
        packet.resize(bytes);
        return packet;
    }
};

struct Ipv6 {
    std::uint32_t version = 6;
    std::uint32_t payload_length = 8;
    std::uint8_t next_header = 6;
    // 3ffe:2501:200:1fff::7 to 3ffe:2501:200:3::1.
    std::array<std::uint8_t, 32> addresses{
        0x3F, 0xFE, 0x25, 0x01, 0x02, 0x00, 0x1F, 0xFF, 0, 0, 0, 0, 0, 0, 0, 7,
        0x3F, 0xFE, 0x25, 0x01, 0x02, 0x00, 0x00, 0x03, 0, 0, 0, 0, 0, 0, 0, 1};
    std::uint32_t source_port = 2794;
    std::uint32_t destination_port = 1766;
    std::size_t bytes = 48;

    [[nodiscard]] Frame packet() const {
        Frame packet;
        packet.push_back(static_cast<std::uint8_t>(version << 4U));
        packet.resize(4);
        append16(packet, payload_length);
        packet.push_back(next_header);
        packet.push_back(64);
        packet.insert(packet.end(), addresses.begin(), addresses.end());
        append16(packet, source_port);
        append16(packet, destination_port);
        packet.resize(bytes);
        return packet;
    }
};

inline Frame frame_of(const Ipv4& ip, std::optional<std::uint32_t> tag = std::nullopt) {
    return ethernet(0x0800, ip.packet(), tag);
}
inline Frame frame_of(const Ipv6& ip, std::optional<std::uint32_t> tag = std::nullopt) {
    return ethernet(0x86DD, ip.packet(), tag);
}

}  // namespace nic
