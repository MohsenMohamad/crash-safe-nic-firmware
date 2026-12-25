#include "host/reference/classifier.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "host/reference/command.hpp"
#include "host/reference/settings.hpp"
#include "tests/directed/traffic.hpp"

// The frames of docs/verification/stage-2.md, with the outcomes written there.
namespace {

using directed::Address;
using directed::Bytes;
using directed::cut_to;
using directed::Flow;
using directed::from_hex;
using directed::packet;
using directed::rss_config;
using directed::RssCommand;
using directed::tagged;
using directed::with;
using nic::reference::Conditions;
using nic::reference::Limits;
using nic::reference::Settings;

constexpr Limits kPrimary{.pairs = 4, .unicast = 16, .multicast = 32};
constexpr std::uint32_t kLength = 0x102;
constexpr std::uint32_t kLink = 0x103;
constexpr std::uint32_t kMode = 0x104;
constexpr std::uint32_t kVlan = 0x105;

/// The value that `classify_end` must have.
std::uint32_t outcome(const Bytes& frame, const Settings& settings,
                      const Conditions& conditions = {}) {
    const auto found = classify(frame, conditions, settings);
    return found.drop ? 0x100U + static_cast<std::uint32_t>(*found.drop) : found.pair;
}

Settings after(std::initializer_list<Bytes> commands) {
    Settings settings = reset_settings(kPrimary, nic::reference::kFactoryAddress);
    for (const Bytes& command : commands) {
        settings = apply(command, settings, kPrimary);
    }
    return settings;
}

std::uint32_t hash(const Bytes& frame, std::size_t input, const nic::reference::Key& key) {
    return nic::reference::toeplitz(key, nic::reference::hash_inputs(frame).at(input).bytes);
}

std::vector<std::uint32_t> outcomes(std::initializer_list<Bytes> frames, const Settings& settings) {
    std::vector<std::uint32_t> found;
    for (const Bytes& frame : frames) {
        found.push_back(outcome(frame, settings));
    }
    return found;
}

using Pairs = std::vector<std::uint32_t>;

TEST(FrozenFrames, HaveTheBytesOfThePage) {
    EXPECT_EQ(packet(Flow::f3),
              from_hex("02 4e 49 43 00 01 02 00 00 00 00 99 08 00"
                       "45 00 00 28 00 01 00 00 40 06 00 00 26 1b cd 1e d1 8e a3 06"
                       "bc 64 08 a9 00 00 00 00 00 00 00 00 50 02 ff ff 00 00 00 00 00 00 00 00"
                       "00 00"));
    EXPECT_EQ(packet(Flow::f6),
              from_hex("02 4e 49 43 00 01 02 00 00 00 00 99 86 dd"
                       "60 00 00 00 00 14 06 40 3f fe 25 01 02 00 1f ff 00 00 00 00 00 00 00 07"
                       "3f fe 25 01 02 00 00 03 00 00 00 00 00 00 00 01"
                       "0a ea 06 e6 00 00 00 00 00 00 00 00 50 02 ff ff 00 00 00 00"));
    EXPECT_EQ(packet(Flow::f3, directed::kUdp).at(23), 17);
    EXPECT_EQ(packet(Flow::f6, directed::kUdp).at(20), 17);
    EXPECT_EQ(packet(Flow::f3, directed::kOther).at(23), 1);
}

/// The vectors that Microsoft publishes for its example key.
TEST(Toeplitz, GivesThePublishedHashes) {
    struct Vector {
        Flow flow;
        std::uint32_t ports;
        std::uint32_t addresses;
    };
    for (const Vector& vector : std::vector<Vector>{{Flow::f1, 0x51CCC178, 0x323E8FC2},
                                                    {Flow::f2, 0xC626B0EA, 0xD718262A},
                                                    {Flow::f3, 0xAFC7327F, 0x82989176},
                                                    {Flow::f4, 0x10E828A2, 0x5D1809C5},
                                                    {Flow::f6, 0x40207D3D, 0x2CC18CD5}}) {
        const Bytes frame = packet(vector.flow);
        ASSERT_EQ(nic::reference::hash_inputs(frame).size(), 2U);
        EXPECT_EQ(hash(frame, 0, nic::reference::kExampleKey), vector.ports);
        EXPECT_EQ(hash(frame, 1, nic::reference::kExampleKey), vector.addresses);
    }
    EXPECT_EQ(hash(directed::exchanged_f1(), 0, nic::reference::kExampleKey), 0xFDE799B2);
}

TEST(Toeplitz, UsesEveryByteOfTheKey) {
    nic::reference::Key key{};
    for (std::size_t i = 0; i < key.size(); ++i) {
        key.at(i) = static_cast<std::uint8_t>(i + 1);
    }
    EXPECT_EQ(hash(packet(Flow::f1), 0, key), 0x393A1EE5);
    EXPECT_EQ(hash(packet(Flow::f2), 0, key), 0x89869808);
    EXPECT_EQ(hash(packet(Flow::f3), 0, key), 0xDDB2B270);
    EXPECT_EQ(hash(packet(Flow::f4), 0, key), 0x731569F9);
    EXPECT_EQ(hash(packet(Flow::f6), 0, key), 0xB82E0B7F);
}

TEST(Classifier, SelectsByRss) {
    const Settings settings = after({rss_config()});
    EXPECT_EQ(outcomes({packet(Flow::f1), packet(Flow::f2), packet(Flow::f3), packet(Flow::f6),
                        directed::exchanged_f1()},
                       settings),
              (Pairs{0, 2, 3, 1, 2}));
}

TEST(Classifier, SelectsByTheFixedKeyWithoutRss) {
    const auto pairs = [](const Settings& settings) {
        return outcomes({packet(Flow::f1), packet(Flow::f2), packet(Flow::f3), packet(Flow::f4),
                         packet(Flow::f6)},
                        settings);
    };
    EXPECT_EQ(pairs(after({directed::set_pairs(4)})), (Pairs{0, 2, 3, 2, 1}));
    EXPECT_EQ(pairs(after({directed::set_pairs(3)})), (Pairs{1, 1, 2, 0, 0}));
    EXPECT_EQ(pairs(after({directed::set_pairs(2)})), (Pairs{0, 0, 1, 0, 1}));
    EXPECT_EQ(pairs(after({directed::set_pairs(1)})), (Pairs{0, 0, 0, 0, 0}));
    RssCommand other;
    other.key = directed::counting_key();
    EXPECT_EQ(pairs(after({rss_config(other)})), (Pairs{1, 0, 0, 1, 3}));
    EXPECT_EQ(pairs(after({rss_config(other), directed::set_pairs(4)})), (Pairs{0, 2, 3, 2, 1}));
}

TEST(Classifier, UsesTheMask) {
    const auto pair = [](std::uint16_t mask, bool twos) {
        RssCommand fields;
        fields.mask = mask;
        if (twos) {
            fields.entry = [](std::uint32_t) { return 2; };
        }
        return outcome(packet(Flow::f3), after({rss_config(fields)}));
    };
    EXPECT_EQ(pair(0, true), 2U);
    EXPECT_EQ(pair(1, false), 1U);
    EXPECT_EQ(pair(63, false), 3U);
    EXPECT_EQ(pair(127, false), 3U);
}

TEST(Classifier, PrefersThePortsIfTheirTypeIsEnabled) {
    const auto pairs = [](std::uint32_t types) {
        RssCommand fields;
        fields.types = types;
        fields.unclassified = 3;
        return outcomes({packet(Flow::f3), packet(Flow::f4)}, after({rss_config(fields)}));
    };
    EXPECT_EQ(pairs(0x02), (Pairs{3, 2}));
    EXPECT_EQ(pairs(0x01), (Pairs{2, 1}));
    EXPECT_EQ(pairs(0x00), (Pairs{3, 3}));
    RssCommand no_udp;
    no_udp.types = 0x3B;
    EXPECT_EQ(outcome(packet(Flow::f3, directed::kUdp), after({rss_config()})), 3U);
    EXPECT_EQ(outcome(packet(Flow::f3, directed::kUdp), after({rss_config(no_udp)})), 2U);
}

TEST(Classifier, KnowsEachHashType) {
    const auto pairs = [](std::uint32_t types) {
        RssCommand fields = directed::wide_table();
        fields.types = types;
        std::vector<Bytes> frames;
        for (const Flow flow : {Flow::f3, Flow::f6}) {
            for (const std::uint8_t protocol : {directed::kTcp, directed::kUdp, directed::kOther}) {
                frames.push_back(packet(flow, protocol));
            }
        }
        const Settings settings = after({rss_config(fields)});
        Pairs found;
        for (const Bytes& frame : frames) {
            found.push_back(outcome(frame, settings));
        }
        return found;
    };
    EXPECT_EQ(pairs(0x01), (Pairs{2, 2, 2, 1, 1, 1}));
    EXPECT_EQ(pairs(0x02), (Pairs{3, 1, 1, 1, 1, 1}));
    EXPECT_EQ(pairs(0x04), (Pairs{1, 3, 1, 1, 1, 1}));
    EXPECT_EQ(pairs(0x08), (Pairs{1, 1, 1, 2, 2, 2}));
    EXPECT_EQ(pairs(0x10), (Pairs{1, 1, 1, 3, 1, 1}));
    EXPECT_EQ(pairs(0x20), (Pairs{1, 1, 1, 1, 3, 1}));
    EXPECT_EQ(pairs(0x3F), (Pairs{3, 3, 2, 3, 3, 2}));
}

TEST(Classifier, LooksPastATagAndOptions) {
    const Settings settings = after({directed::add_vlan(5), rss_config()});
    const Bytes f3 = packet(Flow::f3);
    EXPECT_EQ(outcome(tagged(f3, 5), settings), 3U);
    EXPECT_EQ(outcome(directed::with_options(f3), settings), 3U);
    EXPECT_EQ(outcome(with(f3, 20, {0x20, 0}), settings), 2U);
    EXPECT_EQ(outcome(with(f3, 20, {0, 1}), settings), 2U);
    EXPECT_EQ(outcome(cut_to(f3, 36), settings), 2U);
    EXPECT_EQ(outcome(with(f3, 16, {0, 22}), settings), 2U);
}

TEST(Classifier, TakesOnlyTheAddressesBehindAnExtensionHeader) {
    RssCommand fields;
    fields.entry = [](std::uint32_t i) { return i / 32; };
    const Settings settings = after({rss_config(fields)});
    const Bytes extended = directed::with_hop_by_hop(packet(Flow::f6));
    EXPECT_EQ(extended.size(), 82U);
    EXPECT_EQ(outcome(extended, settings), 2U);
    EXPECT_EQ(outcome(packet(Flow::f6), settings), 1U);
}

TEST(Classifier, KnowsBothSidesOfEachLimitOfAHeader) {
    const Settings settings = after({directed::add_vlan(5), rss_config(directed::wide_table())});
    for (const directed::HeaderCase& each : directed::header_cases()) {
        EXPECT_EQ(outcome(each.frame, settings), each.pair) << each.name;
    }
}

TEST(Classifier, SendsFramesWithoutATypeToTheirQueue) {
    const Bytes arp = directed::raw_frame(
        directed::kBroadcast, directed::joined({from_hex("08 06"), directed::zeros(46)}));
    const Bytes other = packet(Flow::f3, directed::kOther);
    EXPECT_EQ(outcomes({arp, other}, after({directed::set_pairs(4)})), (Pairs{0, 2}));
    EXPECT_EQ(outcomes({arp, other}, after({rss_config(directed::wide_table())})), (Pairs{1, 2}));
}

TEST(Classifier, FiltersAddresses) {
    const Settings none = after({});
    const auto plain = [](const Address& address) { return directed::plain_frame(address); };
    EXPECT_EQ(outcome(plain(directed::kFactory), none), 0U);
    EXPECT_EQ(outcome(plain(directed::kBroadcast), none), 0U);
    EXPECT_EQ(outcome(plain(directed::kA), none), kMode);
    EXPECT_EQ(outcome(plain(directed::kA), after({directed::set_promiscuous(1)})), 0U);
    EXPECT_EQ(outcome(plain(directed::kA), after({directed::set_address(directed::kA)})), 0U);
    EXPECT_EQ(outcome(plain(directed::kFactory), after({directed::set_address(directed::kA)})),
              kMode);
    EXPECT_EQ(outcome(plain(directed::kA), after({directed::mac_table(17, 0)})), 0U);
    EXPECT_EQ(outcome(plain(directed::kA), after({directed::mac_table(0, 33)})), kMode);
    const Bytes group = plain(directed::multicast(0));
    EXPECT_EQ(outcome(group, none), kMode);
    EXPECT_EQ(outcome(group, after({directed::set_all_multicast(1)})), 0U);
    EXPECT_EQ(outcome(plain(directed::kA), after({directed::set_all_multicast(1)})), kMode);
    EXPECT_EQ(outcome(group, after({directed::mac_table(0, 33)})), 0U);
    EXPECT_EQ(outcome(group, after({directed::mac_table(17, 0)})), kMode);
}

TEST(Classifier, ComparesEveryByteOfAnAddress) {
    const Settings full = after({directed::mac_table(16, 32)});
    for (const Address& address :
         {directed::kFactory, directed::kBroadcast, directed::unicast(0), directed::unicast(15),
          directed::multicast(0), directed::multicast(31)}) {
        EXPECT_EQ(outcome(directed::plain_frame(address), full), 0U);
        for (std::size_t i = 0; i < address.size(); ++i) {
            Address other = address;
            other.at(i) ^= i == 0 ? 0x04 : 0x80;
            EXPECT_EQ(outcome(directed::plain_frame(other), full), kMode) << i;
        }
    }
    const Settings crossed = after({directed::mac_table({directed::multicast(0)}, {directed::kA})});
    EXPECT_EQ(outcome(directed::plain_frame(directed::multicast(0)), crossed), kMode);
    EXPECT_EQ(outcome(directed::plain_frame(directed::kA), crossed), kMode);
}

TEST(Classifier, FiltersVlans) {
    const Settings none = after({});
    const Bytes broadcast = tagged(directed::plain_frame(directed::kBroadcast), 7);
    EXPECT_EQ(outcome(broadcast, none), kVlan);
    EXPECT_EQ(outcome(tagged(directed::plain_frame(directed::kFactory), 7), none), kVlan);
    EXPECT_EQ(outcome(tagged(directed::plain_frame(directed::kA), 7),
                      after({directed::set_promiscuous(1)})),
              0U);
    EXPECT_EQ(outcome(broadcast, none, {.link_up = true, .vlan_filter = false}), 0U);
    const Settings two = after({directed::add_vlan(7), directed::add_vlan(4'095)});
    const auto with_tag = [&](std::uint16_t control) {
        return outcome(tagged(directed::plain_frame(directed::kBroadcast), control), two);
    };
    for (const std::uint16_t control : std::initializer_list<std::uint16_t>{
             0x1007, 0x2007, 0x4007, 0x8007, 0xE007, 0xF007, 0x0FFF, 0xFFFF}) {
        EXPECT_EQ(with_tag(control), 0U) << control;
    }
    for (const std::uint16_t control : std::initializer_list<std::uint16_t>{
             0x1008, 0xE008, 0x0027, 0x0107, 0x0807, 0x0FFE, 0x07FF}) {
        EXPECT_EQ(with_tag(control), kVlan) << control;
    }
}

TEST(Classifier, TakesAShortFrameAsUntagged) {
    const Settings none = after({});
    const auto broadcast = [](std::string_view rest) {
        return directed::raw_frame(directed::kBroadcast, from_hex(rest));
    };
    EXPECT_EQ(outcome(broadcast("81 00"), none), 0U);
    EXPECT_EQ(outcome(broadcast("81 00 00 07 08"), none), 0U);
    EXPECT_EQ(outcome(broadcast("81 00 00 07 08 00"), none), kVlan);
}

TEST(Classifier, TakesTheFirstReason) {
    const Settings none = after({});
    const Conditions down{.link_up = false, .vlan_filter = true};
    const Bytes to_d = directed::plain_frame(directed::kFactory);
    for (const std::size_t length : {0U, 13U, 1519U}) {
        EXPECT_EQ(outcome(cut_to(to_d, length), none), kLength) << length;
    }
    for (const std::size_t length : {14U, 1518U}) {
        EXPECT_EQ(outcome(cut_to(to_d, length), none), 0U) << length;
    }
    EXPECT_EQ(outcome(cut_to(to_d, 13), none, down), kLength);
    EXPECT_EQ(outcome(directed::plain_frame(directed::kA), none, down), kLink);
    EXPECT_EQ(outcome(tagged(directed::plain_frame(directed::kA), 7), none), kMode);
    EXPECT_EQ(outcome(tagged(to_d, 7), none), kVlan);
}

}  // namespace
