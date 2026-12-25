#pragma once

// The control commands of docs/spec/host-interface.md as bytes, class and command
// included.

#include <cstdint>
#include <span>
#include <vector>

using Command = std::vector<std::uint8_t>;

// The bits of the offered features that the commands need.
constexpr std::uint64_t ctrl_vq = 1ULL << 17U;
constexpr std::uint64_t ctrl_rx = 1ULL << 18U;
constexpr std::uint64_t ctrl_vlan = 1ULL << 19U;
constexpr std::uint64_t mq = 1ULL << 22U;
constexpr std::uint64_t ctrl_mac_addr = 1ULL << 23U;
constexpr std::uint64_t notf_coal = 1ULL << 53U;
constexpr std::uint64_t rss = 1ULL << 60U;
constexpr std::uint64_t offered = 0x1020000100CF0020;

void append16(Command& command, std::uint32_t value);
void append32(Command& command, std::uint32_t value);

Command promisc(std::uint8_t value);
Command allmulti(std::uint8_t value);
Command mac_addr(std::span<const std::uint8_t, 6> address);
Command vlan_add(std::uint32_t identifier);
Command vlan_del(std::uint32_t identifier);
Command vq_pairs(std::uint32_t count);
Command coal_tx(std::uint32_t max_packets, std::uint32_t max_usecs);
Command coal_rx(std::uint32_t max_packets, std::uint32_t max_usecs);

// Byte `byte` of entry `entry` in a list whose addresses begin with `kind`. All
// entries differ.
std::uint8_t address_byte(std::uint8_t kind, std::uint32_t entry, std::uint32_t byte);
constexpr std::uint8_t unicast_kind = 0x02;
constexpr std::uint8_t multicast_kind = 0x33;
Command mac_table(std::uint32_t unicast, std::uint32_t multicast);

struct Rss {
    std::uint32_t hash_types = 0x3F;
    std::uint32_t mask = 7;
    std::uint32_t unclassified = 1;
    std::vector<std::uint32_t> table = {0, 1, 0, 1, 1, 1, 0, 0};
    std::uint32_t max_tx_vq = 2;
    std::uint8_t key_length = 40;
    std::uint32_t key_bytes = 40;  // Byte k of the key is 0x80 + k.
};
Command rss_config(const Rss& fields = {});
// With `size` entries that go through the queue pairs below `pairs`.
Rss rss_table(std::uint32_t size, std::uint32_t pairs);
