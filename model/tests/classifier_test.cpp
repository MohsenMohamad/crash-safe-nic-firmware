// RXC-01, CTL-20 to CTL-24 and the table of hash types, one field at a time.

#include "model/classifier.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <random>
#include <span>
#include <vector>

#include "interface/observation.hpp"
#include "interface/settings.h"
#include "interface/testbench.hpp"
#include "model/settings.hpp"
#include "model/tests/frames.hpp"

namespace nic {
namespace {

constexpr std::uint32_t kLength = DROP_BASE + 2;
constexpr std::uint32_t kLink = DROP_BASE + 3;
constexpr std::uint32_t kMode = DROP_BASE + 4;
constexpr std::uint32_t kVlan = DROP_BASE + 5;

// Published results for the example key. The IPv6 ones come from the same source.
constexpr std::uint32_t kIpv4Hash = 0x323E8FC2;
constexpr std::uint32_t kTcpv4Hash = 0x51CCC178;
constexpr std::uint32_t kIpv6Hash = 0x2CC18CD5;
constexpr std::uint32_t kTcpv6Hash = 0x40207D3D;

constexpr std::array<std::uint8_t, 40> kExampleKey{
    0x6d, 0x5a, 0x56, 0xda, 0x25, 0x5b, 0x0e, 0xc2, 0x41, 0x67, 0x25, 0x3d, 0x43, 0xa3,
    0x8f, 0xb0, 0xd0, 0xca, 0x2b, 0xcb, 0xae, 0x7b, 0x30, 0xb4, 0x77, 0xcb, 0x2d, 0xa3,
    0x80, 0x30, 0xf2, 0x0c, 0x6a, 0x42, 0xb7, 0x3b, 0xbe, 0xac, 0x01, 0xfa};

constexpr std::array<std::uint8_t, 6> kBroadcast{0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
constexpr std::array<std::uint8_t, 6> kUnicast{0x02, 0x11, 0x22, 0x33, 0x44, 0x55};
constexpr std::array<std::uint8_t, 6> kMulticast{0x01, 0x00, 0x5E, 0x00, 0x00, 0x01};

/// The definition: each set input bit adds the 32 key bits from its own position on. The
/// model moves a window over the key instead.
std::uint32_t defined_hash(std::span<const std::uint8_t> key, std::span<const std::uint8_t> input) {
    const auto bit = [](std::span<const std::uint8_t> bytes, std::size_t i) {
        return (std::uint32_t{bytes[i / 8]} >> (7 - (i % 8))) & 1U;
    };
    std::uint32_t hash = 0;
    for (std::size_t i = 0; i < input.size() * 8; ++i) {
        for (std::size_t k = 0; k < 32 && bit(input, i) != 0; ++k) {
            hash ^= bit(key, i + k) << (31 - k);
        }
    }
    return hash;
}

class Classifier : public testing::TestWithParam<Profile> {
  public:
    static void put(Bank& bank, std::uint32_t offset, std::uint32_t byte) {
        const std::uint32_t shift = 8 * (offset % 4);
        bank.word(offset) = (bank.word(offset) & ~(0xFFU << shift)) | (byte << shift);
    }
    static void put_address(Bank& bank, std::uint32_t offset,
                            const std::array<std::uint8_t, 6>& address) {
        for (std::uint32_t i = 0; i < 6; ++i) {
            put(bank, offset + i, address.at(i));
        }
    }
    static void allow_vlan(Bank& bank, std::uint32_t vlan) {
        put(bank, 0x200 + (vlan / 8), std::uint32_t{1} << (vlan % 8));
    }

    /// RSS with the example key and a table in which entry i is i, so that the result of
    /// a hash is its low bits.
    static void turn_rss_on(Bank& bank, std::uint32_t types, std::uint32_t mask,
                            std::uint32_t unclassified) {
        bank.word(SET_RSS) = 1U | (mask << 8U) | (unclassified << 16U);
        bank.word(SET_HASH_TYPES) = types;
        for (std::uint32_t i = 0; i < 40; ++i) {
            put(bank, 0x20 + i, kExampleKey.at(i));
        }
        for (std::uint32_t i = 0; i < 128; ++i) {
            put(bank, 0x100 + i, i);
        }
    }

    [[nodiscard]] std::uint32_t result(const Frame& frame, const Bank& bank) const {
        return classify(frame, bank, sizes_, {.link_up = true, .vlan_negotiated = true});
    }

    /// The complete hash that steers without RSS: no legal count shows so much of it.
    /// 0 means no hash type.
    [[nodiscard]] std::uint32_t hash(const Frame& frame) const {
        Bank bank = factory_settings();
        bank.word(SET_PAIRS) = 0xFFFFFFFF;
        bank.word(SET_RX_MODE) = 1;
        return result(frame, bank);
    }

    Sizes sizes_ = GetParam() == Profile::primary
                       ? Sizes{.pairs = 4, .unicast_entries = 16, .multicast_entries = 32}
                       : Sizes{.pairs = 2, .unicast_entries = 2, .multicast_entries = 2};
    Bank reset_ = factory_settings();
};

INSTANTIATE_TEST_SUITE_P(Frames, Classifier, testing::Values(Profile::primary, Profile::small),
                         [](const testing::TestParamInfo<Profile>& profile) {
                             return profile.param == Profile::primary ? "primary" : "small";
                         });

// --- Length, link and the order of the reasons

TEST_P(Classifier, Length) {
    for (const std::size_t size : {0U, 1U, 13U, 1519U, 65535U}) {
        EXPECT_EQ(result(Frame(size, 0xFF), reset_), kLength) << size;
    }
    for (const std::size_t size : {14U, 1518U}) {
        EXPECT_EQ(result(to_address(kBroadcast, size), reset_), 0) << size;
    }
}

TEST_P(Classifier, FirstReasonWins) {
    const Conditions down{.link_up = false, .vlan_negotiated = true};
    const Conditions up{.link_up = true, .vlan_negotiated = true};
    const Frame foreign = ethernet(0x88B5, Frame(40), 5, kUnicast);
    EXPECT_EQ(classify(Frame(13), reset_, sizes_, down), kLength);
    EXPECT_EQ(classify(foreign, reset_, sizes_, down), kLink);
    EXPECT_EQ(classify(foreign, reset_, sizes_, up), kMode);
    EXPECT_EQ(classify(ethernet(0x88B5, Frame(40), 5), reset_, sizes_, up), kVlan);
    EXPECT_EQ(classify(ethernet(0x88B5, Frame(40), 5), reset_, sizes_, down), kLink);
    EXPECT_EQ(classify(ethernet(0x88B5, Frame(40)), reset_, sizes_, up), 0);
}

// --- Destination address

TEST_P(Classifier, OwnAddressInEveryBit) {
    EXPECT_EQ(result(to_address(kFactoryMac), reset_), 0);
    for (std::uint32_t bit = 0; bit < 48; ++bit) {
        std::array<std::uint8_t, 6> address = kFactoryMac;
        address.at(bit / 8) ^= static_cast<std::uint8_t>(1U << (bit % 8));
        EXPECT_EQ(result(to_address(address), reset_), kMode) << bit;
    }
}

TEST_P(Classifier, BroadcastInEveryBit) {
    EXPECT_EQ(result(to_address(kBroadcast), reset_), 0);
    for (std::uint32_t bit = 0; bit < 48; ++bit) {
        std::array<std::uint8_t, 6> address = kBroadcast;
        address.at(bit / 8) ^= static_cast<std::uint8_t>(1U << (bit % 8));
        EXPECT_EQ(result(to_address(address), reset_), kMode) << bit;
    }
}

TEST_P(Classifier, Modes) {
    struct Case {
        std::uint32_t mode;
        bool unicast;
        bool multicast;
    };
    for (const Case& c : std::to_array<Case>({
             {.mode = 0x0, .unicast = false, .multicast = false},
             {.mode = 0x1, .unicast = true, .multicast = true},   // Promiscuous.
             {.mode = 0x2, .unicast = false, .multicast = true},  // All-multicast.
             {.mode = 0x4, .unicast = true, .multicast = false},  // Unicast overflow.
             {.mode = 0x8, .unicast = false, .multicast = true},  // Multicast overflow.
         })) {
        reset_.word(SET_RX_MODE) = c.mode;
        EXPECT_EQ(result(to_address(kUnicast), reset_), c.unicast ? 0 : kMode) << c.mode;
        EXPECT_EQ(result(to_address(kMulticast), reset_), c.multicast ? 0 : kMode) << c.mode;
        EXPECT_EQ(result(to_address(kFactoryMac), reset_), 0) << c.mode;
        EXPECT_EQ(result(to_address(kBroadcast), reset_), 0) << c.mode;
    }
}

// Every entry of both lists, with the count at and above it.
TEST_P(Classifier, FilterEntries) {
    struct List {
        std::uint32_t count;
        std::uint32_t first;
        std::uint32_t entries;
        std::array<std::uint8_t, 6> address;
        std::uint32_t other_count;
    };
    for (const List& list : {List{.count = SET_UNICAST_COUNT,
                                  .first = 0x400,
                                  .entries = sizes_.unicast_entries,
                                  .address = kUnicast,
                                  .other_count = SET_MULTICAST_COUNT},
                             List{.count = SET_MULTICAST_COUNT,
                                  .first = 0x480,
                                  .entries = sizes_.multicast_entries,
                                  .address = kMulticast,
                                  .other_count = SET_UNICAST_COUNT}}) {
        for (std::uint32_t entry = 0; entry < list.entries; ++entry) {
            Bank bank = reset_;
            put_address(bank, list.first + (8 * entry), list.address);
            bank.word(list.count) = entry;
            bank.word(list.other_count) = 2;
            EXPECT_EQ(result(to_address(list.address), bank), kMode) << entry;
            bank.word(list.count) = entry + 1;
            EXPECT_EQ(result(to_address(list.address), bank), 0) << entry;
            // Bytes 0, 3, 4 and 5 are at the ends of the two words.
            for (const std::size_t byte : {0U, 3U, 4U, 5U}) {
                std::array<std::uint8_t, 6> other = list.address;
                other.at(byte) ^= 0x80;
                EXPECT_EQ(result(to_address(other), bank), kMode) << entry;
            }
        }
    }
}

// An entry may be of the other kind, and then accepts nothing.
TEST_P(Classifier, ListsHoldTheirOwnKind) {
    reset_.word(SET_UNICAST_COUNT) = 1;
    reset_.word(SET_MULTICAST_COUNT) = 1;
    put_address(reset_, 0x400, kMulticast);
    put_address(reset_, 0x480, kUnicast);
    EXPECT_EQ(result(to_address(kMulticast), reset_), kMode);
    EXPECT_EQ(result(to_address(kUnicast), reset_), kMode);
}

// --- VLAN

TEST_P(Classifier, VlanFilterInEveryIdentifier) {
    for (std::uint32_t vlan = 0; vlan < 4096; ++vlan) {
        Bank bank = reset_;
        allow_vlan(bank, vlan);
        EXPECT_EQ(result(ethernet(0x88B5, Frame(40), vlan), bank), 0) << vlan;
        // Priority bits are no part of the identifier.
        EXPECT_EQ(result(ethernet(0x88B5, Frame(40), 0xF000 | vlan), bank), 0) << vlan;
        for (const std::uint32_t other : {(vlan + 1) % 4096, (vlan + 32) % 4096, vlan ^ 0x800U}) {
            EXPECT_EQ(result(ethernet(0x88B5, Frame(40), other), bank), kVlan) << vlan;
        }
    }
}

TEST_P(Classifier, WhatTheVlanStepLeavesAlone) {
    const Conditions not_negotiated{.link_up = true, .vlan_negotiated = false};
    const Frame tagged = ethernet(0x88B5, Frame(40), 5);
    EXPECT_EQ(result(tagged, reset_), kVlan);
    EXPECT_EQ(classify(tagged, reset_, sizes_, not_negotiated), 0);
    // The other tag type of 802.1ad, and the neighbor of 0x8100.
    EXPECT_EQ(result(ethernet(0x88A8, Frame(40)), reset_), 0);
    EXPECT_EQ(result(ethernet(0x8101, Frame(40)), reset_), 0);
    // 18 bytes hold a tag, 17 do not.
    EXPECT_EQ(result(ethernet(0x88B5, {}, 5), reset_), kVlan);
    EXPECT_EQ(result(ethernet(0x8100, Frame(3)), reset_), 0);
    EXPECT_EQ(result(ethernet(0x8100), reset_), 0);
    EXPECT_EQ(result(ethernet(0x8100, {}, std::nullopt, kBroadcast), reset_), 0);
}

// Step 1 accepts the address of a broadcast, step 5 still applies. Step 2 skips step 5.
TEST_P(Classifier, BroadcastIsTaggedToo) {
    const Frame broadcast = ethernet(0x88B5, Frame(40), 5, kBroadcast);
    EXPECT_EQ(result(broadcast, reset_), kVlan);
    for (const std::uint32_t mode : {2U, 4U, 8U}) {
        reset_.word(SET_RX_MODE) = mode;
        EXPECT_EQ(result(broadcast, reset_), kVlan) << mode;
    }
    reset_.word(SET_RX_MODE) = 1;
    EXPECT_EQ(result(broadcast, reset_), 0);
    EXPECT_EQ(result(ethernet(0x88B5, Frame(40), 5, kUnicast), reset_), 0);
}

// --- Hash and hash types

TEST_P(Classifier, PublishedHashes) {
    EXPECT_EQ(hash(frame_of(Ipv4{})), kTcpv4Hash);
    EXPECT_EQ(hash(frame_of(Ipv4{.protocol = 17})), kTcpv4Hash);
    EXPECT_EQ(hash(frame_of(Ipv4{.protocol = 1})), kIpv4Hash);
    EXPECT_EQ(hash(frame_of(Ipv6{})), kTcpv6Hash);
    EXPECT_EQ(hash(frame_of(Ipv6{.next_header = 17})), kTcpv6Hash);
    EXPECT_EQ(hash(frame_of(Ipv6{.next_header = 1})), kIpv6Hash);
    EXPECT_EQ(hash(ethernet(0x0806, Ipv4{}.packet())), 0);
}

// The two results that the handoff works out.
TEST_P(Classifier, PairsWithoutRss) {
    for (const std::uint32_t pairs : {1U, 2U, 3U, 4U}) {
        reset_.word(SET_PAIRS) = pairs;
        EXPECT_EQ(result(frame_of(Ipv4{}), reset_), kTcpv4Hash % pairs) << pairs;
        EXPECT_EQ(result(frame_of(Ipv4{.flags_and_offset = 0x2000}), reset_), kIpv4Hash % pairs);
        EXPECT_EQ(result(ethernet(0x88B5, Frame(40)), reset_), 0);
    }
    EXPECT_EQ(result(frame_of(Ipv4{}), reset_), 0);
    EXPECT_EQ(result(frame_of(Ipv4{.flags_and_offset = 0x2000}), reset_), 2);
    // Nothing of RSS counts while it is off.
    turn_rss_on(reset_, 0, 127, 3);
    reset_.word(SET_RSS) &= ~1U;
    put(reset_, SET_RSS_KEY, 0);
    EXPECT_EQ(result(frame_of(Ipv4{.flags_and_offset = 0x2000}), reset_), 2);
}

TEST_P(Classifier, Ipv4Fields) {
    struct Case {
        Ipv4 ip;
        std::uint32_t hash;
    };
    for (const Case& c : std::to_array<Case>({
             // Version.
             {.ip = {.version = 3}, .hash = 0},
             {.ip = {.version = 5}, .hash = 0},
             {.ip = {.version = 6}, .hash = 0},
             // Header length: below 20 bytes, options, the longest one.
             {.ip = {.header_words = 4}, .hash = 0},
             {.ip = {.header_words = 0}, .hash = 0},
             {.ip = {.header_words = 6, .total_length = 28, .bytes = 28}, .hash = kTcpv4Hash},
             {.ip = {.header_words = 15, .total_length = 64, .bytes = 64}, .hash = kTcpv4Hash},
             // The frame holds the complete header, or misses its last byte.
             {.ip = {.total_length = 20, .bytes = 20}, .hash = kIpv4Hash},
             {.ip = {.total_length = 20, .bytes = 19}, .hash = 0},
             {.ip = {.header_words = 6, .total_length = 40, .bytes = 24}, .hash = kIpv4Hash},
             {.ip = {.header_words = 6, .total_length = 40, .bytes = 23}, .hash = 0},
             // Total length: below the header, equal to it, and at the end of the ports.
             {.ip = {.total_length = 19}, .hash = 0},
             {.ip = {.total_length = 0}, .hash = 0},
             {.ip = {.header_words = 6, .total_length = 23}, .hash = 0},
             {.ip = {.total_length = 20}, .hash = kIpv4Hash},
             {.ip = {.total_length = 23}, .hash = kIpv4Hash},
             {.ip = {.total_length = 24}, .hash = kTcpv4Hash},
             {.ip = {.header_words = 6, .total_length = 27}, .hash = kIpv4Hash},
             // The frame ends in the ports, or behind them.
             {.ip = {.bytes = 23}, .hash = kIpv4Hash},
             {.ip = {.bytes = 24}, .hash = kTcpv4Hash},
             {.ip = {.total_length = 0xFFFF, .bytes = 24}, .hash = kTcpv4Hash},
             // Padding behind the packet.
             {.ip = {.total_length = 24, .bytes = 46}, .hash = kTcpv4Hash},
             {.ip = {.total_length = 23, .bytes = 46}, .hash = kIpv4Hash},
             // Fragments: more fragments, and the first and last bit of the offset.
             {.ip = {.flags_and_offset = 0x2000}, .hash = kIpv4Hash},
             {.ip = {.flags_and_offset = 0x0001}, .hash = kIpv4Hash},
             {.ip = {.flags_and_offset = 0x0100}, .hash = kIpv4Hash},
             {.ip = {.flags_and_offset = 0x1000}, .hash = kIpv4Hash},
             {.ip = {.flags_and_offset = 0x4000}, .hash = kTcpv4Hash},  // Do not fragment.
             {.ip = {.flags_and_offset = 0x8000}, .hash = kTcpv4Hash},  // Reserved.
             // Protocols beside TCP and UDP.
             {.ip = {.protocol = 5}, .hash = kIpv4Hash},
             {.ip = {.protocol = 7}, .hash = kIpv4Hash},
             {.ip = {.protocol = 16}, .hash = kIpv4Hash},
             {.ip = {.protocol = 18}, .hash = kIpv4Hash},
         })) {
        EXPECT_EQ(hash(frame_of(c.ip)), c.hash) << testing::PrintToString(c.ip.packet());
        // One tag changes nothing.
        EXPECT_EQ(hash(frame_of(c.ip, 5)), c.hash) << testing::PrintToString(c.ip.packet());
    }
}

TEST_P(Classifier, Ipv6Fields) {
    struct Case {
        Ipv6 ip;
        std::uint32_t hash;
    };
    for (const Case& c : std::to_array<Case>({
             {.ip = {.version = 4}, .hash = 0},
             {.ip = {.version = 5}, .hash = 0},
             {.ip = {.version = 7}, .hash = 0},
             {.ip = {.bytes = 39}, .hash = 0},
             {.ip = {.bytes = 40}, .hash = kIpv6Hash},
             {.ip = {.bytes = 43}, .hash = kIpv6Hash},
             {.ip = {.bytes = 44}, .hash = kTcpv6Hash},
             {.ip = {.payload_length = 0}, .hash = kIpv6Hash},
             {.ip = {.payload_length = 3}, .hash = kIpv6Hash},
             {.ip = {.payload_length = 4}, .hash = kTcpv6Hash},
             {.ip = {.payload_length = 0xFFFF}, .hash = kTcpv6Hash},
             // Extension headers: hop-by-hop, fragment.
             {.ip = {.next_header = 0}, .hash = kIpv6Hash},
             {.ip = {.next_header = 44}, .hash = kIpv6Hash},
             {.ip = {.next_header = 5}, .hash = kIpv6Hash},
             {.ip = {.next_header = 18}, .hash = kIpv6Hash},
         })) {
        EXPECT_EQ(hash(frame_of(c.ip)), c.hash) << testing::PrintToString(c.ip.packet());
        EXPECT_EQ(hash(frame_of(c.ip, 5)), c.hash) << testing::PrintToString(c.ip.packet());
    }
}

TEST_P(Classifier, TypeFieldDecides) {
    const Frame v4 = Ipv4{}.packet();
    const Frame v6 = Ipv6{}.packet();
    EXPECT_EQ(hash(ethernet(0x0801, v4)), 0);
    EXPECT_EQ(hash(ethernet(0x86DC, v6)), 0);
    EXPECT_EQ(hash(ethernet(0x86DD, v4)), 0);
    EXPECT_EQ(hash(ethernet(0x0800, v6)), 0);
    // A second tag is not looked past.
    Frame second_tag;
    append16(second_tag, 7);
    append16(second_tag, 0x0800);
    EXPECT_EQ(hash(ethernet(0x8100, joined(second_tag, v4), 5)), 0);
    EXPECT_EQ(hash(ethernet(0x0800, v4, 5)), kTcpv4Hash);
}

/// The queue pair for each set of enabled types, for each kind of frame.
TEST_P(Classifier, FirstEnabledType) {
    struct Kind {
        Frame frame;
        std::uint32_t port_type;
        std::uint32_t ip_type;
        std::uint32_t port_hash;
        std::uint32_t ip_hash;
    };
    const std::vector<Kind> kinds = {
        {frame_of(Ipv4{}), 1U << 1U, 1U << 0U, kTcpv4Hash, kIpv4Hash},
        {frame_of(Ipv4{.protocol = 17}), 1U << 2U, 1U << 0U, kTcpv4Hash, kIpv4Hash},
        {frame_of(Ipv4{.protocol = 1}), 0, 1U << 0U, 0, kIpv4Hash},
        {frame_of(Ipv6{}), 1U << 4U, 1U << 3U, kTcpv6Hash, kIpv6Hash},
        {frame_of(Ipv6{.next_header = 17}), 1U << 5U, 1U << 3U, kTcpv6Hash, kIpv6Hash},
        {frame_of(Ipv6{.next_header = 1}), 0, 1U << 3U, 0, kIpv6Hash},
        {ethernet(0x88B5, Frame(40)), 0, 0, 0, 0},
    };
    for (std::uint32_t types = 0; types < 64; ++types) {
        turn_rss_on(reset_, types, 127, 0xC5);
        for (const Kind& kind : kinds) {
            std::uint32_t expected = 0xC5;
            if ((types & kind.port_type) != 0) {
                expected = kind.port_hash & 127U;
            } else if ((types & kind.ip_type) != 0) {
                expected = kind.ip_hash & 127U;
            }
            EXPECT_EQ(result(kind.frame, reset_), expected) << types;
        }
    }
}

TEST_P(Classifier, MaskSelectsTheEntry) {
    for (std::uint32_t entries = 1; entries <= 128; entries *= 2) {
        turn_rss_on(reset_, 0x3F, entries - 1, 0xC5);
        EXPECT_EQ(result(frame_of(Ipv4{}), reset_), kTcpv4Hash & (entries - 1)) << entries;
        EXPECT_EQ(result(frame_of(Ipv6{}), reset_), kTcpv6Hash & (entries - 1)) << entries;
    }
    // The specification: with 128 entries the index is 120. The pair count has no say.
    put(reset_, 0x100 + 120, 3);
    EXPECT_EQ(result(frame_of(Ipv4{}), reset_), 3);
    put(reset_, 0x100 + 120, 2);
    EXPECT_EQ(result(frame_of(Ipv4{}), reset_), 2);
}

// Random keys and inputs against the definition of the hash.
TEST_P(Classifier, HashOfRandomKeys) {
    for (std::uint32_t seed = 0; seed < 300; ++seed) {
        std::mt19937_64 random{seed};
        const auto byte = [&] { return static_cast<std::uint8_t>(random()); };
        turn_rss_on(reset_, 0x3F, 127, 0xC5);
        std::array<std::uint8_t, 40> key{};
        for (std::uint32_t i = 0; i < 40; ++i) {
            key.at(i) = byte();
            put(reset_, 0x20 + i, key.at(i));
        }
        Ipv4 v4;
        Ipv6 v6;
        std::ranges::generate(v4.addresses, byte);
        std::ranges::generate(v6.addresses, byte);
        v4.source_port = v6.source_port = random() & 0xFFFFU;
        v4.destination_port = v6.destination_port = random() & 0xFFFFU;
        Frame ports;
        append16(ports, v4.source_port);
        append16(ports, v4.destination_port);
        const Frame v4_input = joined({v4.addresses.begin(), v4.addresses.end()}, ports);
        const Frame v6_input = joined({v6.addresses.begin(), v6.addresses.end()}, ports);
        EXPECT_EQ(result(frame_of(v4), reset_), defined_hash(key, v4_input) & 127U);
        EXPECT_EQ(result(frame_of(v6), reset_), defined_hash(key, v6_input) & 127U);
        EXPECT_EQ(hash(frame_of(v6)), defined_hash(kExampleKey, v6_input));
    }
}

// --- Settings that no command allows. The result is free, the sanitizers watch the rest.

TEST_P(Classifier, ImpossibleSettingsStayInsideTheBank) {
    const std::vector<Frame> frames = {frame_of(Ipv4{}),       frame_of(Ipv6{}),
                                       frame_of(Ipv4{}, 4095), to_address(kUnicast),
                                       to_address(kMulticast), Frame(14)};
    for (std::uint32_t seed = 0; seed < 500; ++seed) {
        std::mt19937_64 random{seed};
        Bank bank;
        for (std::uint32_t& word : bank.words) {
            // The extremes are more likely than by chance.
            const std::uint64_t value = random();
            word = value % 4 == 0 ? 0xFFFFFFFF : static_cast<std::uint32_t>(value >> 32U);
        }
        for (const std::uint32_t pairs : {0U, 1U, bank.word(SET_PAIRS)}) {
            bank.word(SET_PAIRS) = pairs;
            for (const Frame& frame : frames) {
                static_cast<void>(result(frame, bank));
            }
        }
    }
    reset_.word(SET_PAIRS) = 0;
    EXPECT_EQ(result(frame_of(Ipv4{}), reset_), 0);
    reset_.word(SET_UNICAST_COUNT) = 0xFFFFFFFF;
    reset_.word(SET_MULTICAST_COUNT) = 0xFFFFFFFF;
    EXPECT_EQ(result(to_address(kUnicast), reset_), kMode);
    EXPECT_EQ(result(to_address(kMulticast), reset_), kMode);
    turn_rss_on(reset_, 0xFFFFFFFF, 0xFF, 0xFFFF);
    EXPECT_LT(result(frame_of(Ipv4{}), reset_), 128);
}

}  // namespace
}  // namespace nic
