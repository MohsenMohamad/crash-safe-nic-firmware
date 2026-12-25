#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <vector>

#include "bench.hpp"
#include "driver.hpp"
#include "host/checks/check.hpp"
#include "interface/registers.h"
#include "interface/settings.h"
#include "interface/testbench.hpp"
#include "stimuli.hpp"
#include "traffic.hpp"

// The device alone, and the test plays the CPU: W-CTL-19, W-CTL-36, W-CTL-37, W-CTL-41,
// W-SET-09, W-SET-28.
namespace directed {
namespace {

using Values = std::vector<std::uint32_t>;

constexpr std::uint32_t kBegin = 1;
constexpr std::uint32_t kCommit = 2;
constexpr std::uint32_t kDefaults = 3;

/// The CPU that writes a bank and looks at the frames.
class Bank {
  public:
    explicit Bank(const nic::PowerOn& options = {}) : bench_{options} {
        bench_.device().run_until(kMicrosecond);
    }

    [[nodiscard]] DeviceBench& bench() { return bench_; }
    [[nodiscard]] nic::checks::JudgedDevice& device() { return bench_.device(); }

    void begin() { bench_.write(REG_TBL_CTL, kBegin); }
    void commit() { bench_.write(REG_TBL_CTL, kCommit); }
    void set(std::uint32_t offset, std::uint32_t value) {
        device().write(SETTINGS_BASE + offset, value);
    }
    /// One transaction.
    void change(const std::vector<Word>& words) {
        begin();
        for (const Word& word : words) {
            set(word.offset, word.value);
        }
        commit();
    }
    /// A frame that ends at once: its pair or its drop.
    std::uint32_t frame(const Bytes& bytes) {
        const std::uint64_t number = device().receive(bytes, device().now_ns(), 0);
        device().run_until(device().now_ns() + kMicrosecond);
        return bench_.outcome(number).value_or(0xFFFFFFFF);
    }
    /// The bits of ERR_STICKY. FATAL must be pending, and gets cleared.
    std::uint32_t misuse() {
        const std::uint32_t bits = bench_.read(REG_ERR_STICKY);
        EXPECT_EQ(bench_.read(REG_EV_PENDING) & 1U, 1U) << "FATAL is not pending";
        bench_.write(REG_EV_PENDING, 1U << EVENT_FATAL);
        return bits;
    }
    void expect_table(std::uint32_t pairs, std::uint32_t generation) {
        EXPECT_EQ(device().active_word(SET_PAIRS), pairs);
        EXPECT_EQ(bench_.read(REG_TBL_GEN), generation);
    }
    void finish(bool frames = true) {
        using nic::checks::CheckId;
        bench_.finish({CheckId::harness, CheckId::registers,
                       frames ? CheckId::classifier : CheckId::harness});
    }

  private:
    DeviceBench bench_;
};

/// The words of an RSS table of 128 entries with the example key. `entry` gives the
/// pair of an index.
template <typename Entry>
std::vector<Word> rss_words(std::uint32_t types, std::uint32_t unclassified, Entry entry) {
    const Bytes key = RssCommand::example_key();
    // Bit 0 switches RSS on. The mask is above it, then the unclassified pair.
    std::vector<Word> words = {{SET_RSS, 1U | (127U << 8U) | (unclassified << 16U)},
                               {SET_HASH_TYPES, types}};
    for (std::uint32_t i = 0; i < 40; i += 4) {
        words.emplace_back(SET_RSS_KEY + i, key[i] | (std::uint32_t{key[i + 1]} << 8U) |
                                                (std::uint32_t{key[i + 2]} << 16U) |
                                                (std::uint32_t{key[i + 3]} << 24U));
    }
    for (std::uint32_t i = 0; i < 128; i += 4) {
        words.emplace_back(SET_RSS_TABLE + i, entry(i) | (entry(i + 1) << 8U) |
                                                  (entry(i + 2) << 16U) | (entry(i + 3) << 24U));
    }
    return words;
}

/// *Wide* with these types, and VLAN 5.
std::vector<Word> wide_words(std::uint32_t types) {
    std::vector<Word> words = rss_words(types, 1, [](std::uint32_t i) { return i / 8 % 4; });
    words.emplace_back(SET_VLAN, 1U << 5U);
    return words;
}

class W_CTL_19_Device : public Row {};

TEST_F(W_CTL_19_Device, PublishedFlows) {
    Bank bank;
    bank.change(rss_words(0x3F, 0, [](std::uint32_t i) { return i % 4; }));
    const Values seen = {bank.frame(packet(Flow::f1)), bank.frame(packet(Flow::f2)),
                         bank.frame(packet(Flow::f3)), bank.frame(packet(Flow::f6))};
    EXPECT_EQ(seen, (Values{0, 2, 3, 1}));
    trigger(bank.bench().commits() == 1, "a bank with RSS was committed");
    bank.finish();
}

class W_CTL_36 : public Row {
  protected:
    void expect(std::uint32_t types, const Values& pairs) {
        Bank bank;
        bank.change(wide_words(types));
        Values seen;
        for (const Flow flow : {Flow::f3, Flow::f6}) {
            for (const std::uint8_t protocol : {kTcp, kUdp, kOther}) {
                seen.push_back(bank.frame(packet(flow, protocol)));
            }
        }
        EXPECT_EQ(seen, pairs) << "types " << types;
        trigger(bank.bench().commits() == 1, "a bank with these types was committed");
        bank.finish();
    }
};

TEST_F(W_CTL_36, Ipv4) { expect(0x01, {2, 2, 2, 1, 1, 1}); }
TEST_F(W_CTL_36, Tcpv4) { expect(0x02, {3, 1, 1, 1, 1, 1}); }
TEST_F(W_CTL_36, Udpv4) { expect(0x04, {1, 3, 1, 1, 1, 1}); }
TEST_F(W_CTL_36, Ipv6) { expect(0x08, {1, 1, 1, 2, 2, 2}); }
TEST_F(W_CTL_36, Tcpv6) { expect(0x10, {1, 1, 1, 3, 1, 1}); }
TEST_F(W_CTL_36, Udpv6) { expect(0x20, {1, 1, 1, 1, 3, 1}); }
TEST_F(W_CTL_36, NeighborAll) { expect(0x3F, {3, 3, 2, 3, 3, 2}); }

/// The frames whose ports are hashed are the neighbors.
std::vector<HeaderCase> cases(bool ports) {
    std::vector<HeaderCase> list = header_cases();
    std::erase_if(list, [ports](const HeaderCase& each) { return (each.pair == 3) != ports; });
    return list;
}

std::string name_of(const testing::TestParamInfo<HeaderCase>& info) {
    std::string name = info.param.name;
    std::ranges::replace(name, ' ', '_');
    return name;
}

class W_CTL_37 : public Row, public testing::WithParamInterface<HeaderCase> {
  protected:
    void expect_pair() {
        Bank bank;
        bank.change(wide_words(0x3F));
        EXPECT_EQ(bank.frame(GetParam().frame), GetParam().pair) << GetParam().name;
        trigger(bank.bench().commits() == 1, "a bank with RSS was committed");
        bank.finish();
    }
};
TEST_P(W_CTL_37, NoPorts) { expect_pair(); }
INSTANTIATE_TEST_SUITE_P(Header, W_CTL_37, testing::ValuesIn(cases(false)), name_of);

class W_CTL_37_Legal : public W_CTL_37 {};
TEST_P(W_CTL_37_Legal, NeighborPorts) { expect_pair(); }
INSTANTIATE_TEST_SUITE_P(Header, W_CTL_37_Legal, testing::ValuesIn(cases(true)), name_of);

class W_CTL_41 : public Row {
  protected:
    static std::vector<Word> words_of(std::uint32_t offset, const Address& address) {
        return {
            {offset, address[0] | (std::uint32_t{address[1]} << 8U) |
                         (std::uint32_t{address[2]} << 16U) | (std::uint32_t{address[3]} << 24U)},
            {offset + 4, address[4] | (std::uint32_t{address[5]} << 8U)}};
    }
    /// Both lists full.
    static void fill(Bank& bank) {
        std::vector<Word> words = {{SET_UNICAST_COUNT, 16}, {SET_MULTICAST_COUNT, 32}};
        for (std::uint32_t i = 0; i < 16; ++i) {
            words.append_range(words_of(SET_UNICAST + (8 * i), unicast(i)));
        }
        for (std::uint32_t i = 0; i < 32; ++i) {
            words.append_range(words_of(SET_MULTICAST + (8 * i), multicast(i)));
        }
        bank.change(words);
    }
    static std::vector<Address> addresses() {
        return {kFactory, kBroadcast, unicast(0), unicast(15), multicast(0), multicast(31)};
    }
    /// Each address with one byte changed.
    void expect_mode(std::size_t place) {
        Bank bank;
        fill(bank);
        for (Address address : addresses()) {
            address.at(place) ^= place == 0 ? 0x04 : 0x80;
            EXPECT_EQ(bank.frame(plain_frame(address)), kMode);
        }
        trigger(bank.bench().commits() == 1, "two full lists were committed");
        bank.finish();
    }
};

TEST_F(W_CTL_41, Byte0) { expect_mode(0); }
TEST_F(W_CTL_41, Byte1) { expect_mode(1); }
TEST_F(W_CTL_41, Byte2) { expect_mode(2); }
TEST_F(W_CTL_41, Byte3) { expect_mode(3); }
TEST_F(W_CTL_41, Byte4) { expect_mode(4); }
TEST_F(W_CTL_41, Byte5) { expect_mode(5); }

TEST_F(W_CTL_41, WrongList) {
    Bank bank;
    std::vector<Word> words = {{SET_UNICAST_COUNT, 1}, {SET_MULTICAST_COUNT, 1}};
    words.append_range(words_of(SET_UNICAST, multicast(0)));
    words.append_range(words_of(SET_MULTICAST, kA));
    bank.change(words);
    EXPECT_EQ(bank.frame(plain_frame(multicast(0))), kMode);
    EXPECT_EQ(bank.frame(plain_frame(kA)), kMode);
    trigger(bank.bench().commits() == 1, "one entry in each list was committed");
    bank.finish();
}

TEST_F(W_CTL_41, NeighborTheAddresses) {
    Bank bank;
    fill(bank);
    for (const Address& address : addresses()) {
        EXPECT_EQ(bank.frame(plain_frame(address)), 0U);
    }
    trigger(bank.bench().commits() == 1, "two full lists were committed");
    bank.finish();
}

class W_SET_09 : public Row {};

TEST_F(W_SET_09, WritesInTheWrongOrder) {
    Bank bank;
    (void)bank.misuse();  // from the start
    bank.set(SET_PAIRS, 2);
    EXPECT_EQ(bank.misuse(), 2U) << "settings write without BEGIN";
    bank.expect_table(1, 0);
    bank.bench().write(REG_ERR_STICKY, 2);
    (void)bank.misuse();
    bank.commit();
    EXPECT_EQ(bank.misuse(), 2U) << "COMMIT without BEGIN";
    bank.expect_table(1, 0);
    bank.bench().write(REG_ERR_STICKY, 2);
    (void)bank.misuse();
    bank.begin();
    bank.set(SET_PAIRS, 3);
    bank.begin();
    EXPECT_EQ(bank.misuse(), 2U) << "BEGIN twice";
    bank.expect_table(1, 0);
    bank.commit();
    bank.expect_table(3, 1);
    trigger(bank.bench().commits() == 2, "a COMMIT without BEGIN, and one after BEGIN twice");
    bank.finish(false);
}

TEST_F(W_SET_09, NeighborRightOrder) {
    Bank bank;
    bank.change({{SET_PAIRS, 2}});
    bank.expect_table(2, 1);
    EXPECT_EQ(bank.bench().read(REG_ERR_STICKY), 0U);
    trigger(bank.bench().commits() == 1, "BEGIN, a write, COMMIT");
    bank.finish(false);
}

class W_SET_28 : public Row {
  protected:
    /// A value other than the reset value in each kind of setting, with the address of
    /// the device.
    static std::vector<Word> other_values() {
        std::vector<Word> words = rss_words(0x3F, 2, [](std::uint32_t) { return 1U; });
        words.append_range(std::vector<Word>{{SET_RX_MODE, 0xF},
                                             {SET_PAIRS, 4},
                                             {SET_MAC_LOW, 0x33221102},
                                             {SET_MAC_HIGH, 0x5544},
                                             {SET_UNICAST_COUNT, 1},
                                             {SET_MULTICAST_COUNT, 1},
                                             {SET_COALESCING, 7},
                                             {SET_COALESCING + 0x3C, 9},
                                             {SET_VLAN, 0x20},
                                             {SET_VLAN + 0x1FC, 0x80000000}});
        return words;
    }
};

TEST_F(W_SET_28, Defaults) {
    Bank bank;
    bank.change(other_values());
    bank.begin();
    bank.bench().write(REG_TBL_CTL, kDefaults);
    bank.commit();
    for (const Word& word : std::vector<Word>{{SET_RX_MODE, 0},
                                              {SET_PAIRS, 1},
                                              {SET_MAC_LOW, 0x33221102},
                                              {SET_MAC_HIGH, 0x5544},
                                              {SET_UNICAST_COUNT, 0},
                                              {SET_MULTICAST_COUNT, 0},
                                              {SET_COALESCING, 0},
                                              {SET_COALESCING + 0x3C, 0},
                                              {SET_VLAN, 0},
                                              {SET_VLAN + 0x1FC, 0}}) {
        EXPECT_EQ(bank.device().active_word(word.offset), word.value) << word.offset;
    }
    EXPECT_EQ(bank.device().active_word(SET_RSS) & 1U, 0U);
    EXPECT_EQ(bank.bench().read(REG_TBL_GEN), 2U);
    trigger(bank.bench().commits() == 2, "DEFAULTS over other values");
    bank.finish(false);
}

TEST_F(W_SET_28, Misuse) {
    Bank bank;
    (void)bank.misuse();  // from the start
    bank.device().hold_old_generation(true);
    bank.begin();
    EXPECT_EQ(bank.misuse(), 2U) << "BEGIN while an old generation is held";
    bank.expect_table(1, 0);
    bank.device().hold_old_generation(false);
    bank.bench().write(REG_ERR_STICKY, 2);
    (void)bank.misuse();
    bank.bench().write(REG_CC_DONE, 1);
    EXPECT_EQ(bank.misuse(), 8U) << "CC_DONE for an empty slot";
    bank.bench().write(REG_ERR_STICKY, 8);
    (void)bank.misuse();
    bank.device().set_driver_ok(kAllFeatures);
    bank.device().post_command(add_vlan(5));
    bank.bench().write(REG_CC_DONE, 2);
    EXPECT_EQ(bank.misuse(), 8U) << "CC_DONE with a wrong number";
    bank.bench().write(REG_ERR_STICKY, 8);
    (void)bank.misuse();
    bank.bench().write(REG_CC_DONE, 0x8001);
    EXPECT_EQ(bank.misuse(), 8U) << "CC_DONE with a wrong number in bit 15 only";
    EXPECT_EQ(bank.bench().read(REG_CC_STATE), 0x00040001U);
    EXPECT_EQ(bank.bench().read(REG_CC_SEQ), 1U);
    trigger(true, "BEGIN while a generation is held, and three times a wrong CC_DONE");
    bank.finish(false);
}

TEST_F(W_SET_28, SecondBitOfErrSticky) {
    Bank bank;
    (void)bank.misuse();  // from the start
    bank.bench().write(REG_CC_DONE, 1);
    EXPECT_EQ(bank.misuse(), 8U);
    bank.device().set_misuse(1);
    EXPECT_EQ(bank.misuse(), 9U) << "a second bit";
    bank.bench().write(REG_ERR_STICKY, 1);
    EXPECT_EQ(bank.misuse(), 8U) << "one of two bits cleared";
    trigger(true, "a second bit, and one of the two cleared");
    bank.finish(false);
}

/// DEFAULTS is an edit of the shadow, and this edit leaves the address alone.
TEST_F(W_SET_28, DefaultsKeepTheAddressOfTheShadow) {
    Bank bank;
    bank.begin();
    bank.set(SET_MAC_LOW, 0x33221102);
    bank.set(SET_MAC_HIGH, 0x5544);
    bank.bench().write(REG_TBL_CTL, kDefaults);
    bank.commit();
    EXPECT_EQ(bank.device().active_word(SET_MAC_LOW), 0x33221102U);
    EXPECT_EQ(bank.device().active_word(SET_MAC_HIGH), 0x5544U);
    trigger(bank.bench().commits() == 1, "an address, DEFAULTS, COMMIT");
    bank.finish(false);
}

/// Every bit of the listed words is written. Only those that the table names stay, in
/// the shadow, in the active bank and in HOST_STATUS.
TEST_F(W_SET_28, ReservedBitsReadZero) {
    const std::vector<Word> named = {{SET_RX_MODE, 0xF},
                                     {SET_PAIRS, 0xFFFFFFFF},
                                     {SET_MAC_LOW, 0xFFFFFFFF},
                                     {SET_MAC_HIGH, 0xFFFF},
                                     {SET_UNICAST_COUNT, 0xFFFFFFFF},
                                     {SET_MULTICAST_COUNT, 0xFFFFFFFF},
                                     {SET_RSS, 0xFFFFFF01},
                                     {SET_HASH_TYPES, 0xFFFFFFFF},
                                     {SET_RSS_KEY + 0x24, 0xFFFFFFFF},
                                     {SET_COALESCING, 0xFFFFFFFF},
                                     {SET_COALESCING + 0x3C, 0xFFFFFFFF},
                                     {SET_RSS_TABLE + 0x7C, 0xFFFFFFFF},
                                     {SET_VLAN + 0x1FC, 0xFFFFFFFF},
                                     {SET_UNICAST + 0x78, 0xFFFFFFFF},
                                     {SET_UNICAST + 0x7C, 0xFFFF},
                                     {SET_MULTICAST + 0xF8, 0xFFFFFFFF},
                                     {SET_MULTICAST + 0xFC, 0xFFFF}};
    Bank bank;
    bank.begin();
    for (const Word& word : named) {
        bank.set(word.offset, 0xFFFFFFFF);
        EXPECT_EQ(bank.device().read(SETTINGS_BASE + word.offset), word.value) << word.offset;
    }
    bank.commit();
    for (const Word& word : named) {
        EXPECT_EQ(bank.device().active_word(word.offset), word.value) << word.offset;
    }
    bank.bench().write(REG_HOST_STATUS, 0xFFFFFFFF);
    EXPECT_EQ(bank.bench().read(REG_HOST_STATUS), 1U);
    trigger(bank.bench().commits() == 1, "a COMMIT with all bits written");
    bank.finish(false);
}

TEST_F(W_SET_28, NeighborLegalOrder) {
    Bank bank;
    bank.begin();
    bank.bench().write(REG_TBL_CTL, kDefaults);
    bank.commit();
    EXPECT_EQ(bank.bench().read(REG_ERR_STICKY), 0U);
    trigger(bank.bench().commits() == 1, "DEFAULTS and COMMIT");
    bank.finish(false);
}

}  // namespace
}  // namespace directed
