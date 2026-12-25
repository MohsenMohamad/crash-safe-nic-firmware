#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "bench.hpp"
#include "driver.hpp"
#include "interface/settings.h"
#include "interface/testbench.hpp"
#include "traffic.hpp"

// MAC_TABLE_SET and RX_MODE: W-CTL-01 to W-CTL-08, W-CTL-31, W-CTL-34, W-CTL-35.
namespace directed {
namespace {

using Values = std::vector<std::uint32_t>;

/// U(0) to U(count - 1) in both words of each entry, then the same for M.
void expect_lists(const Driver& driver, std::uint32_t unicast_count,
                  std::uint32_t multicast_count) {
    driver.expect_words(
        {{SET_UNICAST_COUNT, unicast_count}, {SET_MULTICAST_COUNT, multicast_count}});
    for (std::uint32_t i = 0; i < unicast_count; ++i) {
        // 0x4455 + i with the high byte first.
        const std::uint32_t last = 0x4455 + i;
        driver.expect_words({{0x400 + (8 * i), 0x33221102},
                             {0x404 + (8 * i), (last >> 8U) | ((last & 0xFFU) << 8U)}});
    }
    for (std::uint32_t i = 0; i < multicast_count; ++i) {
        driver.expect_words({{0x480 + (8 * i), 0x005E0001}, {0x484 + (8 * i), (i + 1) << 8U}});
    }
}

class W_CTL_01 : public Row {};

TEST_F(W_CTL_01, WorkedExampleTwice) {
    Driver driver;
    for (const char* const when : {"after the first", "after the second"}) {
        driver.expect_accepted(worked_example(), when);
        driver.expect_words({{SET_RX_MODE, 0},
                             {SET_UNICAST_COUNT, 1},
                             {SET_MULTICAST_COUNT, 2},
                             {0x400, 0x33221102},
                             {0x404, 0x5544},
                             {0x480, 0x00003333},
                             {0x484, 0x0100},
                             {0x488, 0x005E0001},
                             {0x48C, 0x0100}},
                            when);
    }
    trigger(driver.bench().commands() == 2, "two commands were in the slot");
    driver.finish();
}

TEST_F(W_CTL_01, NeighborLength) {
    Driver driver;
    driver.expect_rejected(without_last_byte(worked_example()), "27 bytes");
    driver.expect_rejected(joined({worked_example(), {0}}), "29 bytes");
    trigger(driver.bench().commands() == 2, "two commands were in the slot");
    driver.finish();
}

/// One count of the worked example is so large that its product wraps.
class WrappingCount : public Row {
  protected:
    void expect_error(const Bytes& bytes) {
        Driver driver;
        driver.expect_rejected(bytes, "the count wraps");
        trigger(driver.bench().commands() == 1, "the command was in the slot");
        driver.finish();
    }
    void expect_same_without_wrap() {
        Driver driver;
        driver.expect_accepted(worked_example(), "the counts are right");
        driver.expect_words({{SET_UNICAST_COUNT, 1}, {SET_MULTICAST_COUNT, 2}});
        trigger(driver.bench().commands() == 1, "the command was in the slot");
        driver.finish();
    }
};

class W_CTL_02 : public WrappingCount {};
TEST_F(W_CTL_02, FirstCountWrapsToFour) {
    expect_error(with(worked_example(), 2, {0x56, 0x55, 0x55, 0x55}));
}
TEST_F(W_CTL_02, NeighborRightCount) { expect_same_without_wrap(); }

class W_CTL_03 : public WrappingCount {};
TEST_F(W_CTL_03, SecondCountWrapsToTheRightLength) {
    expect_error(with(worked_example(), 12, {0x02, 0x00, 0x00, 0x80}));
}
TEST_F(W_CTL_03, NeighborRightCount) { expect_same_without_wrap(); }

class W_CTL_04 : public WrappingCount {};
TEST_F(W_CTL_04, FirstCountWrapsToTheRightLength) {
    expect_error(with(worked_example(), 2, {0x01, 0x00, 0x00, 0x80}));
}
TEST_F(W_CTL_04, NeighborRightCount) { expect_same_without_wrap(); }

class W_CTL_05 : public Row {
  protected:
    void expect(nic::Profile profile, const Bytes& bytes, std::uint32_t mode, std::uint32_t unicast,
                std::uint32_t multicast) {
        Driver driver{{.options = {}, .profile = profile}};
        driver.expect_accepted(bytes, "the list");
        driver.expect_words({{SET_RX_MODE, mode}});
        expect_lists(driver, unicast, multicast);
        trigger(driver.bench().commands() == 1, "the command was in the slot");
        driver.finish();
    }
};

TEST_F(W_CTL_05, BothListsFull) { expect(nic::Profile::primary, mac_table(16, 32), 0, 16, 32); }
TEST_F(W_CTL_05, BothListsFullSmall) { expect(nic::Profile::small, mac_table(2, 2), 0, 2, 2); }
TEST_F(W_CTL_05, NeighborOneTooMany) {
    expect(nic::Profile::primary, mac_table(17, 32), 0x4, 0, 32);
}
TEST_F(W_CTL_05, NeighborOneTooManySmall) {
    expect(nic::Profile::small, mac_table(3, 2), 0x4, 0, 2);
}

class W_CTL_06 : public Row {};

TEST_F(W_CTL_06, MulticastOverflow) {
    Driver driver;
    driver.expect_accepted(mac_table(0, 33), "33 addresses");
    driver.expect_words({{SET_RX_MODE, 0x8}, {SET_UNICAST_COUNT, 0}, {SET_MULTICAST_COUNT, 0}});
    EXPECT_EQ(driver.frame(to(kA, packet(Flow::f3))), kMode);
    trigger(driver.bench().commands() == 1, "the command was in the slot");
    driver.finish();
}

TEST_F(W_CTL_06, NeighborFull) {
    Driver driver;
    driver.expect_accepted(mac_table(0, 32), "32 addresses");
    driver.expect_words({{SET_RX_MODE, 0}});
    expect_lists(driver, 0, 32);
    trigger(driver.bench().commands() == 1, "the command was in the slot");
    driver.finish();
}

class W_CTL_07 : public Row {};

TEST_F(W_CTL_07, SecondCountAroundTheEndOfTheCopy) {
    Driver driver;
    for (const std::uint32_t count : {50U, 51U, 52U}) {
        driver.expect_accepted(mac_table(count, 32), std::to_string(count));
        driver.expect_words({{SET_RX_MODE, 0x4}});
        expect_lists(driver, 0, 32);
    }
    trigger(driver.bench().commands() == 3, "three commands were in the slot");
    driver.finish();
}

TEST_F(W_CTL_07, NeighborInsideTheCopy) {
    Driver driver;
    driver.expect_accepted(mac_table(16, 32), "16");
    driver.expect_words({{SET_RX_MODE, 0}});
    expect_lists(driver, 16, 32);
    trigger(driver.bench().commands() == 1, "the command was in the slot");
    driver.finish();
}

class W_CTL_08 : public Row {
  protected:
    void expect(const Bytes& bytes, std::uint32_t slot, std::uint32_t mode) {
        Driver driver;
        std::uint32_t seen = 0;
        driver.bench().on_before = [&](const nic::Access&) {
            seen = std::max(seen, driver.bench().value(0x400000A0).value_or(0));
        };
        driver.expect_accepted(bytes, "the list");
        driver.expect_words(
            {{SET_RX_MODE, mode}, {SET_UNICAST_COUNT, 0}, {SET_MULTICAST_COUNT, 0}});
        EXPECT_EQ(seen, slot) << "CC_STATE";
        trigger(driver.bench().commands() == 1, "the command was in the slot");
        driver.finish();
    }
};

TEST_F(W_CTL_08, WholeWindow) { expect(mac_table(681, 0), 0x10000001, 0x4); }
TEST_F(W_CTL_08, NeighborTruncated) { expect(mac_table(682, 0), 0x10000003, 0xC); }
TEST_F(W_CTL_08, NeighborTruncatedWithSmallCounts) {
    const Bytes bytes = with(mac_table(682, 0), 2, {0x01, 0x00, 0x00, 0x00});
    expect(with(bytes, 12, {0x00, 0x00, 0x00, 0x00}), 0x10000003, 0xC);
}
TEST_F(W_CTL_08, NeighborTruncatedWithTheLargestCount) {
    expect(with(mac_table(682, 0), 2, {0xFF, 0xFF, 0xFF, 0xFF}), 0x10000003, 0xC);
}

class W_CTL_31 : public Row {};

TEST_F(W_CTL_31, TruncatedCommandEmptiesBothLists) {
    Driver driver;
    driver.prepare({mac_table(2, 2)});
    expect_lists(driver, 2, 2);
    driver.expect_accepted(mac_table(682, 0), "4,102 bytes");
    driver.expect_words({{SET_RX_MODE, 0xC}, {SET_UNICAST_COUNT, 0}, {SET_MULTICAST_COUNT, 0}});
    trigger(driver.bench().commands() == 2, "two commands were in the slot");
    driver.finish();
}

TEST_F(W_CTL_31, NeighborWithoutCtrlRx) {
    Driver driver{{.features = without_feature(18), .options = {}}};
    driver.expect_rejected(mac_table(682, 0), "4,102 bytes without CTRL_RX");
    driver.expect_words({{SET_RX_MODE, 0}});
    trigger(driver.bench().commands() == 1, "the command was in the slot");
    driver.finish();
}

class W_CTL_34 : public Row {};

TEST_F(W_CTL_34, LongListWithAWrongLength) {
    Driver driver;
    for (const Bytes& list : {mac_table(51, 0), mac_table(52, 32)}) {
        driver.expect_rejected(without_last_byte(list), "one byte less");
        driver.expect_rejected(joined({list, {0}}), "one byte more");
    }
    driver.expect_rejected(with(mac_table(681, 0), 2, {0xAA, 0x02, 0x00, 0x00}), "count 682");
    driver.expect_rejected(with(mac_table(681, 0), 2, {0xFF, 0xFF, 0xFF, 0xFF}), "largest count");
    trigger(driver.bench().commands() == 6, "six commands were in the slot");
    driver.finish();
}

TEST_F(W_CTL_34, NeighborRightLength) {
    Driver driver;
    driver.expect_accepted(mac_table(51, 0), "316 bytes");
    driver.expect_accepted(mac_table(52, 32), "514 bytes");
    trigger(driver.bench().commands() == 2, "two commands were in the slot");
    driver.finish();
}

class W_CTL_35 : public Row {};

TEST_F(W_CTL_35, EveryBitAlone) {
    Driver driver;
    const std::vector<Bytes> list = {mac_table(17, 33),  set_promiscuous(1),   set_all_multicast(1),
                                     set_promiscuous(0), set_all_multicast(0), mac_table(0, 33),
                                     mac_table(0, 0)};
    Values modes;
    for (const Bytes& command : list) {
        driver.expect_accepted(command, "a change of RX_MODE");
        modes.push_back(driver.word(SET_RX_MODE));
    }
    EXPECT_EQ(modes, (Values{0xC, 0xD, 0xF, 0xE, 0xC, 0x8, 0x0}));
    trigger(driver.bench().commands() == list.size(), "every command was in the slot");
    driver.finish();
}

TEST_F(W_CTL_35, NeighborPromiscuousAlone) {
    Driver driver;
    driver.expect_accepted(set_promiscuous(1), "PROMISC 1");
    driver.expect_words({{SET_RX_MODE, 0x1}});
    trigger(driver.bench().commands() == 1, "the command was in the slot");
    driver.finish();
}

}  // namespace
}  // namespace directed
