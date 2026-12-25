#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "bench.hpp"
#include "driver.hpp"
#include "interface/settings.h"
#include "traffic.hpp"

// The queue pair of a frame, with RSS and without: W-CTL-14 to W-CTL-21, W-CTL-27 to
// W-CTL-30.
namespace directed {
namespace {

using Pairs = std::vector<std::uint32_t>;

RssCommand with_mask(std::uint16_t mask) {
    RssCommand fields;
    fields.mask = mask;
    return fields;
}

/// Every entry is `pair`.
RssCommand all_entries(std::uint32_t pair) {
    RssCommand fields;
    fields.entry = [pair](std::uint32_t) { return pair; };
    return fields;
}

RssCommand with_types(std::uint32_t types, std::uint16_t unclassified) {
    RssCommand fields;
    fields.types = types;
    fields.unclassified = unclassified;
    return fields;
}

/// The command of Linux after `ethtool -L` with 2 pairs.
RssCommand two_transmit_queues() {
    RssCommand fields;
    fields.max_tx = 2;
    return fields;
}

std::vector<Bytes> all_flows() {
    std::vector<Bytes> frames;
    frames.reserve(kFlows.size());
    for (const Flow flow : kFlows) {
        frames.push_back(packet(flow));
    }
    return frames;
}

/// A row that needs nothing but its commands.
class RssRow : public Row {
  protected:
    void finish(Driver& driver, std::size_t commands) {
        trigger(driver.bench().commands() == commands, "every command was in the slot");
        driver.finish();
    }
};

class W_CTL_14 : public RssRow {};

TEST_F(W_CTL_14, WholeCommand) {
    Driver driver;
    driver.expect_accepted(rss_config(), "309 bytes");
    driver.expect_words({{SET_RSS, 0x00007F01},
                         {SET_HASH_TYPES, 0x3F},
                         {SET_PAIRS, 1},
                         {0x020, 0xDA565A6D},
                         {0x044, 0xFA01ACBE}});
    for (std::uint32_t offset = 0x100; offset < 0x180; offset += 4) {
        driver.expect_words({{offset, 0x03020100}});
    }
    finish(driver, 1);
}

TEST_F(W_CTL_14, NeighborLength) {
    Driver driver;
    driver.expect_rejected(without_last_byte(rss_config()), "308 bytes");
    driver.expect_rejected(joined({rss_config(), {0}}), "310 bytes");
    finish(driver, 2);
}

class W_CTL_15 : public RssRow {};

TEST_F(W_CTL_15, EveryPowerOfTwo) {
    Driver driver;
    Pairs pairs;
    for (const std::uint16_t mask :
         {std::uint16_t{0}, std::uint16_t{1}, std::uint16_t{63}, std::uint16_t{127}}) {
        RssCommand fields = mask == 0 ? all_entries(2) : RssCommand{};
        fields.mask = mask;
        driver.expect_accepted(rss_config(fields), "mask " + std::to_string(mask));
        pairs.push_back(driver.frame(packet(Flow::f3)));
    }
    EXPECT_EQ(pairs, (Pairs{2, 1, 3, 3}));
    finish(driver, 4);
}

TEST_F(W_CTL_15, NeighborOtherMask) {
    Driver driver;
    driver.expect_rejected(rss_config(with_mask(2)), "mask 2");
    driver.expect_rejected(rss_config(with_mask(128)), "mask 128");
    driver.expect_rejected(rss_config(with_mask(255)), "mask 255");
    finish(driver, 3);
}

TEST_F(W_CTL_15, NeighborLargestMask) {
    Driver driver;
    RssCommand fields = with_mask(65'535);
    fields.entries = 0;
    driver.expect_rejected(rss_config(fields), "mask 65,535");
    finish(driver, 1);
}

class W_CTL_16 : public RssRow {};

TEST_F(W_CTL_16, TransmitQueuesBelowTheEntries) {
    Driver driver;
    driver.prepare({set_pairs(4)});
    driver.expect_accepted(rss_config(two_transmit_queues()), "max_tx_vq 2");
    driver.expect_words({{SET_PAIRS, 4}, {SET_RSS, 0x00007F01}});
    EXPECT_EQ(driver.frame(packet(Flow::f3)), 3U);
    finish(driver, 2);
}

TEST_F(W_CTL_16, NeighborOnePair) {
    Driver driver;
    driver.prepare({set_pairs(1)});
    driver.expect_accepted(rss_config(two_transmit_queues()), "max_tx_vq 2");
    driver.expect_words({{SET_PAIRS, 1}, {SET_RSS, 0x00007F01}});
    EXPECT_EQ(driver.frame(packet(Flow::f3)), 3U);
    finish(driver, 2);
}

TEST_F(W_CTL_16, NeighborEntryTooLarge) {
    Driver driver;
    RssCommand fields = two_transmit_queues();
    fields.entry = [](std::uint32_t i) { return i == 127 ? 4 : i % 4; };
    driver.expect_rejected(rss_config(fields), "entry 127 is 4");
    finish(driver, 1);
}

class W_CTL_17 : public RssRow {
  protected:
    static Bytes with_key_length(std::size_t length) {
        RssCommand fields;
        fields.key.resize(length);
        return rss_config(fields);
    }
};

TEST_F(W_CTL_17, OneWrongField) {
    Driver driver;
    for (const std::uint32_t types : {0x40U, 0x100U, 0x80000000U}) {
        driver.expect_rejected(rss_config(with_types(types, 0)), "types " + std::to_string(types));
    }
    driver.expect_rejected(rss_config(with_types(0x3F, 4)), "unclassified 4");
    RssCommand fields;
    fields.max_tx = 0;
    driver.expect_rejected(rss_config(fields), "max_tx_vq 0");
    fields.max_tx = 5;
    driver.expect_rejected(rss_config(fields), "max_tx_vq 5");
    finish(driver, 6);
}

TEST_F(W_CTL_17, WrongKeyLength) {
    Driver driver;
    driver.expect_rejected(with_key_length(39), "key length 39");
    driver.expect_rejected(with_key_length(41), "key length 41");
    finish(driver, 2);
}

TEST_F(W_CTL_17, NeighborLimits) {
    Driver driver;
    driver.expect_accepted(rss_config(), "R");
    RssCommand fields = with_types(0x3F, 3);
    fields.max_tx = 1;
    driver.expect_accepted(rss_config(fields), "unclassified 3, max_tx_vq 1");
    finish(driver, 2);
}

class W_CTL_18 : public RssRow {};

TEST_F(W_CTL_18, PairsSwitchRssOff) {
    Driver driver;
    driver.prepare({set_pairs(4), rss_config(all_entries(1))});
    EXPECT_EQ(driver.frame(packet(Flow::f3)), 1U);
    driver.expect_accepted(set_pairs(4), "4 pairs again");
    EXPECT_EQ(driver.word(SET_RSS) & 1U, 0U);
    EXPECT_EQ(driver.frame(packet(Flow::f3)), 3U);
    finish(driver, 3);
}

TEST_F(W_CTL_18, NeighborRejected) {
    Driver driver;
    driver.prepare({set_pairs(4), rss_config(all_entries(1))});
    driver.expect_rejected(set_pairs(5), "5 pairs");
    EXPECT_EQ(driver.frame(packet(Flow::f3)), 1U);
    finish(driver, 3);
}

class W_CTL_19 : public RssRow {};

TEST_F(W_CTL_19, PublishedFlows) {
    Driver driver;
    driver.prepare({rss_config()});
    EXPECT_EQ(
        driver.frames({packet(Flow::f1), packet(Flow::f2), packet(Flow::f3), packet(Flow::f6)}),
        (Pairs{0, 2, 3, 1}));
    finish(driver, 1);
}

TEST_F(W_CTL_19, NeighborExchangedEnds) {
    Driver driver;
    driver.prepare({rss_config()});
    EXPECT_EQ(driver.frame(exchanged_f1()), 2U);
    finish(driver, 1);
}

class W_CTL_20 : public RssRow {};

TEST_F(W_CTL_20, TypesOfTcp) {
    Driver driver;
    Pairs pairs;
    for (const std::uint32_t types : {0x02U, 0x01U, 0x00U}) {
        driver.expect_accepted(rss_config(with_types(types, 3)), std::to_string(types));
        pairs.push_back(driver.frame(packet(Flow::f3)));
        pairs.push_back(driver.frame(packet(Flow::f4)));
    }
    EXPECT_EQ(pairs, (Pairs{3, 2, 2, 1, 3, 3}));
    finish(driver, 3);
}

TEST_F(W_CTL_20, NeighborUdp) {
    Driver driver;
    driver.prepare({rss_config(with_types(0x02, 3))});
    EXPECT_EQ(driver.frame(packet(Flow::f4, kUdp)), 3U);
    finish(driver, 1);
}

/// F4 is a flow whose addresses alone give another pair than its ports. The trigger of
/// a planted defect of the device needs all types.
TEST_F(W_CTL_20, NeighborAllTypes) {
    Driver driver;
    driver.prepare({rss_config()});
    EXPECT_EQ(driver.frame(packet(Flow::f4)), 2U);
    finish(driver, 1);
}

class W_CTL_21 : public RssRow {};

TEST_F(W_CTL_21, PortsOfUdp) {
    Driver driver;
    driver.prepare({rss_config()});
    EXPECT_EQ(driver.frame(packet(Flow::f3, kUdp)), 3U);
    finish(driver, 1);
}

TEST_F(W_CTL_21, NeighborWithoutUdp) {
    Driver driver;
    driver.prepare({rss_config(with_types(0x3B, 0))});
    EXPECT_EQ(driver.frame(packet(Flow::f3, kUdp)), 2U);
    finish(driver, 1);
}

class W_CTL_27 : public RssRow {};

TEST_F(W_CTL_27, FixedKeyForEveryNumberOfPairs) {
    Driver driver;
    driver.expect_accepted(set_pairs(4), "4 pairs");
    EXPECT_EQ(driver.frames(all_flows()), (Pairs{0, 2, 3, 2, 1}));
    driver.expect_accepted(set_pairs(3), "3 pairs");
    EXPECT_EQ(driver.frames(all_flows()), (Pairs{1, 1, 2, 0, 0}));
    driver.expect_accepted(set_pairs(2), "2 pairs");
    EXPECT_EQ(driver.frames(all_flows()), (Pairs{0, 0, 1, 0, 1}));
    driver.expect_accepted(set_pairs(1), "1 pair");
    EXPECT_EQ(driver.frames(all_flows()), (Pairs{0, 0, 0, 0, 0}));
    finish(driver, 4);
}

TEST_F(W_CTL_27, NeighborKeyOfTheCommand) {
    Driver driver;
    RssCommand fields;
    fields.key = counting_key();
    driver.prepare({rss_config(fields)});
    EXPECT_EQ(driver.frames(all_flows()), (Pairs{1, 0, 0, 1, 3}));
    driver.expect_accepted(set_pairs(4), "RSS off");
    EXPECT_EQ(driver.frames(all_flows()), (Pairs{0, 2, 3, 2, 1}));
    finish(driver, 2);
}

class W_CTL_28 : public RssRow {
  protected:
    void expect(const Bytes& frame, std::size_t size, std::uint32_t pair) {
        Driver driver;
        driver.prepare({add_vlan(5), rss_config()});
        EXPECT_EQ(frame.size(), size);
        EXPECT_EQ(driver.frame(frame), pair);
        finish(driver, 2);
    }
};

TEST_F(W_CTL_28, Tagged) { expect(tagged(packet(Flow::f3), 5), 64, 3); }
TEST_F(W_CTL_28, Options) { expect(with_options(packet(Flow::f3)), 64, 3); }
TEST_F(W_CTL_28, FirstFragment) { expect(with(packet(Flow::f3), 20, {0x20, 0x00}), 60, 2); }
TEST_F(W_CTL_28, LaterFragment) { expect(with(packet(Flow::f3), 20, {0x00, 0x01}), 60, 2); }
TEST_F(W_CTL_28, EndsInThePorts) { expect(cut_to(packet(Flow::f3), 36), 36, 2); }
TEST_F(W_CTL_28, PacketEndsInThePorts) { expect(with(packet(Flow::f3), 16, {0, 22}), 60, 2); }
TEST_F(W_CTL_28, NeighborComplete) { expect(packet(Flow::f3), 60, 3); }

class W_CTL_29 : public RssRow {
  protected:
    void expect(const Bytes& frame, std::uint32_t pair) {
        Driver driver;
        RssCommand fields;
        fields.entry = [](std::uint32_t i) { return i / 32; };
        driver.prepare({rss_config(fields)});
        EXPECT_EQ(driver.frame(frame), pair);
        finish(driver, 1);
    }
};

TEST_F(W_CTL_29, ExtensionHeader) { expect(with_hop_by_hop(packet(Flow::f6)), 2); }
TEST_F(W_CTL_29, NeighborWithoutIt) { expect(packet(Flow::f6), 1); }

class W_CTL_30 : public RssRow {
  protected:
    void expect(const Bytes& command, const Pairs& pairs) {
        Driver driver;
        driver.prepare({command});
        const Bytes arp = raw_frame(kBroadcast, joined({{0x08, 0x06}, zeros(46)}));
        EXPECT_EQ(driver.frames({arp, packet(Flow::f3, kOther)}), pairs);
        finish(driver, 1);
    }
};

TEST_F(W_CTL_30, WithoutRss) { expect(set_pairs(4), {0, 2}); }
TEST_F(W_CTL_30, NeighborWithRss) { expect(rss_config(wide_table()), {1, 2}); }

}  // namespace
}  // namespace directed
