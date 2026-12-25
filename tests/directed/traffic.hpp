#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

/// The commands and frames of docs/verification/stage-2.md. tests/reference holds
/// their bytes against that page.
namespace directed {

using Bytes = std::vector<std::uint8_t>;
using Address = std::array<std::uint8_t, 6>;

/// `02 00 05 00`
[[nodiscard]] Bytes from_hex(std::string_view text);
/// One after the other.
[[nodiscard]] Bytes joined(std::initializer_list<Bytes> parts);
/// This many bytes, all 0.
[[nodiscard]] Bytes zeros(std::size_t count);

inline constexpr Address kFactory = {0x02, 0x4E, 0x49, 0x43, 0x00, 0x01};  // D
inline constexpr Address kA = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};
inline constexpr Address kB = {0x02, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE};
inline constexpr Address kBroadcast = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
/// U(i) and M(i)
[[nodiscard]] Address unicast(std::uint32_t index);
[[nodiscard]] Address multicast(std::uint32_t index);

// Commands

[[nodiscard]] Bytes set_promiscuous(std::uint8_t value);
[[nodiscard]] Bytes set_all_multicast(std::uint8_t value);
/// The 28 bytes of W-CTL-01.
[[nodiscard]] Bytes worked_example();
[[nodiscard]] Bytes mac_table(const std::vector<Address>& unicast,
                              const std::vector<Address>& multicast);
/// MT(nu, nm)
[[nodiscard]] Bytes mac_table(std::uint32_t unicast, std::uint32_t multicast);
[[nodiscard]] Bytes set_address(const Address& address);
[[nodiscard]] Bytes add_vlan(std::uint16_t identifier);
[[nodiscard]] Bytes delete_vlan(std::uint16_t identifier);
[[nodiscard]] Bytes set_pairs(std::uint16_t pairs);
[[nodiscard]] Bytes coalesce_tx(std::uint32_t packets, std::uint32_t usecs);
[[nodiscard]] Bytes coalesce_rx(std::uint32_t packets, std::uint32_t usecs);

/// R, with what a row changes.
struct RssCommand {
    std::uint32_t types = 0x3F;
    std::uint16_t mask = 127;
    std::uint16_t unclassified = 0;
    std::function<std::uint32_t(std::uint32_t)> entry = [](std::uint32_t i) { return i % 4; };
    std::uint16_t max_tx = 4;
    Bytes key = example_key();
    /// The number of entries, if it is not mask + 1.
    int entries = -1;

    static Bytes example_key();
};
[[nodiscard]] Bytes rss_config(const RssCommand& fields = {});
/// *Wide*
[[nodiscard]] RssCommand wide_table();
/// `01 02 ... 28`
[[nodiscard]] Bytes counting_key();

[[nodiscard]] Bytes without_last_byte(Bytes bytes);
/// Replaces bytes from this place on.
[[nodiscard]] Bytes with(Bytes bytes, std::size_t offset, std::initializer_list<std::uint8_t> part);
[[nodiscard]] Bytes cut_to(Bytes bytes, std::size_t size);

// Frames

enum class Flow : std::uint8_t { f1, f2, f3, f4, f6 };
inline constexpr std::array<Flow, 5> kFlows = {Flow::f1, Flow::f2, Flow::f3, Flow::f4, Flow::f6};
inline constexpr std::uint8_t kTcp = 6;
inline constexpr std::uint8_t kUdp = 17;
inline constexpr std::uint8_t kOther = 1;

/// 60 bytes for IPv4 and 74 for IPv6, to D.
[[nodiscard]] Bytes packet(Flow flow, std::uint8_t protocol = kTcp);
/// F1 with both ends exchanged.
[[nodiscard]] Bytes exchanged_f1();
[[nodiscard]] Bytes to(const Address& destination, Bytes frame);
/// Puts `81 00` and these two bytes in front of the type.
[[nodiscard]] Bytes tagged(Bytes frame, std::uint16_t control);
/// Destination, source, then these bytes.
[[nodiscard]] Bytes raw_frame(const Address& destination, const Bytes& rest);
/// F3 with an IPv4 header of 24 bytes, 64 bytes.
[[nodiscard]] Bytes with_options(Bytes frame);
/// F6 with a hop-by-hop header before TCP, 82 bytes.
[[nodiscard]] Bytes with_hop_by_hop(Bytes frame);

/// W-CTL-37: a frame and its pair with *Wide*, all hash types and VLAN 5. 3 stands for
/// the ports, 2 for the addresses, 1 for no type.
struct HeaderCase {
    std::string name;
    Bytes frame;
    std::uint32_t pair = 0;

    friend void PrintTo(const HeaderCase& each, std::ostream* out) { *out << each.name; }
};
[[nodiscard]] std::vector<HeaderCase> header_cases();

/// 60 bytes with a type that has no hash.
[[nodiscard]] Bytes plain_frame(const Address& destination);

}  // namespace directed
