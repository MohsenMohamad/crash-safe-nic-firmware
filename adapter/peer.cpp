#include "adapter/peer.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "adapter/checksum.hpp"

namespace nic {
namespace {

using Bytes = std::span<const std::uint8_t>;

constexpr std::array<std::uint8_t, 6> kPeerMac{0x02, 0x4e, 0x49, 0x43, 0xff, 0x02};
constexpr std::array<std::uint8_t, 4> kPeerAddress{10, 0, 0, 2};
constexpr std::array<std::uint8_t, 6> kBroadcast{0xff, 0xff, 0xff, 0xff, 0xff, 0xff};

constexpr std::size_t kEthernetHeader = 14;
constexpr std::uint16_t kTypeIpv4 = 0x0800;
constexpr std::uint16_t kTypeArp = 0x0806;

std::uint16_t big_endian_16(Bytes bytes, std::size_t offset) {
    return static_cast<std::uint16_t>((bytes[offset] << 8) | bytes[offset + 1]);
}

void put_big_endian_16(std::span<std::uint8_t> bytes, std::size_t offset, std::uint16_t value) {
    bytes[offset] = static_cast<std::uint8_t>(value >> 8U);
    bytes[offset + 1] = static_cast<std::uint8_t>(value & 0xFFU);
}

std::vector<std::uint8_t> to_sender(Bytes request) {
    std::vector<std::uint8_t> reply{request.begin(), request.end()};
    std::ranges::copy(request.subspan(6, 6), reply.begin());
    std::ranges::copy(kPeerMac, reply.begin() + 6);
    return reply;
}

/// RFC 826: hardware type 1, protocol IPv4, address sizes 6 and 4, operation 1.
std::optional<PeerAnswer> answer_arp(Bytes frame) {
    constexpr std::array<std::uint8_t, 8> kRequest{0, 1, 8, 0, 6, 4, 0, 1};
    constexpr std::size_t kLength = 28;
    if (frame.size() < kEthernetHeader + kLength) {
        return std::nullopt;
    }
    const Bytes arp = frame.subspan(kEthernetHeader, kLength);
    if (!std::ranges::equal(arp.first(8), kRequest) ||
        !std::ranges::equal(arp.subspan(24, 4), kPeerAddress)) {
        return std::nullopt;
    }
    std::vector<std::uint8_t> reply = to_sender(frame.first(kEthernetHeader + kLength));
    const auto answer = std::span{reply}.subspan(kEthernetHeader);
    answer[7] = 2;
    std::ranges::copy(kPeerMac, answer.subspan(8).begin());
    std::ranges::copy(kPeerAddress, answer.subspan(14).begin());
    std::ranges::copy(arp.subspan(8, 10), answer.subspan(18).begin());
    return PeerAnswer{.echo = std::nullopt, .frame = std::move(reply)};
}

/// RFC 791 and RFC 792. Fragments and wrong checksums get no answer.
std::optional<PeerAnswer> answer_ping(Bytes frame) {
    constexpr std::size_t kMinimumHeader = 20;
    constexpr std::size_t kEchoHeader = 8;
    constexpr std::uint16_t kFragment = 0x3FFF;
    constexpr std::uint8_t kIcmp = 1;
    constexpr std::uint8_t kEchoRequest = 8;

    const Bytes packet = frame.subspan(kEthernetHeader);
    if (packet.size() < kMinimumHeader || packet[0] >> 4U != 4) {
        return std::nullopt;
    }
    const std::size_t header = std::size_t{packet[0] & 0x0FU} * 4;
    const std::size_t length = big_endian_16(packet, 2);
    if (header < kMinimumHeader || length < header + kEchoHeader || length > packet.size()) {
        return std::nullopt;
    }
    const Bytes icmp = packet.subspan(header, length - header);
    if ((big_endian_16(packet, 6) & kFragment) != 0 || packet[9] != kIcmp ||
        !std::ranges::equal(packet.subspan(16, 4), kPeerAddress) ||
        internet_checksum(packet.first(header)) != 0 || internet_checksum(icmp) != 0 ||
        icmp[0] != kEchoRequest || icmp[1] != 0) {
        return std::nullopt;
    }
    std::vector<std::uint8_t> reply = to_sender(frame.first(kEthernetHeader + length));
    const auto answer = std::span{reply}.subspan(kEthernetHeader);
    // Exchanging the two addresses does not change the checksum of the header.
    std::ranges::copy(packet.subspan(12, 4), answer.subspan(16).begin());
    std::ranges::copy(kPeerAddress, answer.subspan(12).begin());
    const auto echo = answer.subspan(header);
    echo[0] = 0;
    put_big_endian_16(echo, 2, 0);
    put_big_endian_16(echo, 2, internet_checksum(echo));
    return PeerAnswer{.echo = PeerAnswer::Echo{.identifier = big_endian_16(icmp, 4),
                                               .sequence = big_endian_16(icmp, 6)},
                      .frame = std::move(reply)};
}

}  // namespace

std::optional<PeerAnswer> answer_as_peer(std::span<const std::uint8_t> frame) {
    if (frame.size() < kEthernetHeader) {
        return std::nullopt;
    }
    const Bytes destination = frame.first(6);
    const bool to_peer = std::ranges::equal(destination, kPeerMac);
    switch (big_endian_16(frame, 12)) {
        case kTypeArp:
            return to_peer || std::ranges::equal(destination, kBroadcast) ? answer_arp(frame)
                                                                          : std::nullopt;
        case kTypeIpv4:
            return to_peer ? answer_ping(frame) : std::nullopt;
        default:
            return std::nullopt;
    }
}

}  // namespace nic
