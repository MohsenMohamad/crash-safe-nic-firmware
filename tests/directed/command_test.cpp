#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "bench.hpp"
#include "driver.hpp"
#include "host/checks/spec.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/settings.h"
#include "interface/testbench.hpp"
#include "traffic.hpp"

// The commands without a list: W-CTL-09 to W-CTL-13, W-CTL-22, W-CTL-23, W-CTL-25,
// W-CTL-26, W-CTL-32, W-CTL-33, W-CTL-38 to W-CTL-40.
namespace directed {
namespace {

namespace spec = nic::checks::spec;
using Values = std::vector<std::uint32_t>;

/// A row that ends when each command has its answer.
class CommandRow : public Row {
  protected:
    void finish(Driver& driver, std::size_t answers) {
        trigger(driver.bench().answers().size() == answers, "every command was answered");
        driver.finish();
    }
    void expect_rejected(const std::vector<Bytes>& list) {
        Driver driver;
        for (std::size_t i = 0; i < list.size(); ++i) {
            driver.expect_rejected(list[i], "command " + std::to_string(i));
        }
        finish(driver, list.size());
    }
    void expect_accepted(const std::vector<Bytes>& list) {
        Driver driver;
        for (std::size_t i = 0; i < list.size(); ++i) {
            driver.expect_accepted(list[i], "command " + std::to_string(i));
        }
        finish(driver, list.size());
    }
};

class W_CTL_09 : public CommandRow {};

TEST_F(W_CTL_09, LongerThanTheWindow) { expect_rejected({joined({add_vlan(5), zeros(4'093)})}); }

TEST_F(W_CTL_09, NeighborFourBytes) {
    Driver driver;
    driver.expect_accepted(add_vlan(5), "VLAN 5");
    driver.expect_words({{SET_VLAN, 0x20}});
    finish(driver, 1);
}

class W_CTL_10 : public CommandRow {};

TEST_F(W_CTL_10, WrongValuesAndLengths) {
    std::vector<Bytes> list;
    for (const std::uint8_t command : {std::uint8_t{0}, std::uint8_t{1}}) {
        list.push_back({0, command, 2});
        list.push_back({0, command, 0xFF});
        list.push_back({0, command});
        list.push_back({0, command, 1, 0});
    }
    expect_rejected(list);
}

TEST_F(W_CTL_10, NeighborZeroAndOne) {
    Driver driver;
    Values modes;
    for (const std::string_view command : {"00 00 00", "00 00 01", "00 01 00", "00 01 01"}) {
        driver.expect_accepted(from_hex(command), command);
        modes.push_back(driver.word(SET_RX_MODE));
    }
    EXPECT_EQ(modes, (Values{0, 1, 1, 3}));
    finish(driver, 4);
}

class W_CTL_11 : public CommandRow {};

TEST_F(W_CTL_11, FirstAndLastIdentifier) {
    Driver driver;
    for (const std::string_view command :
         {"02 00 00 00", "02 00 21 00", "02 00 ff 0f", "02 00 21 00", "02 01 22 00"}) {
        driver.expect_accepted(from_hex(command), command);
    }
    driver.expect_words({{0x200, 1}, {0x204, 2}, {0x208, 0}, {0x3F8, 0}, {0x3FC, 0x80000000}});
    finish(driver, 5);
}

TEST_F(W_CTL_11, NeighborTooLarge) {
    expect_rejected({from_hex("02 00 00 10"), from_hex("02 00 ff ff")});
}

class W_CTL_12 : public CommandRow {
  protected:
    /// The first two words of the configuration space before each access, up to and
    /// behind COMMIT and CC_DONE.
    struct Reads {
        std::vector<Values> before_commit;
        std::vector<Values> before_answer;
        std::vector<Values> after_answer;
    };
    Reads reads_around(const Bytes& command, std::uint32_t status) {
        Driver driver;
        Bench& bench = driver.bench();
        bench.keep_entries();
        bench.on_before = [&](const nic::Access&) { bench.machine().read_config(); };
        EXPECT_EQ(driver.command(command), status);
        bench.on_before = nullptr;
        Reads reads;
        std::vector<Values>* now = &reads.before_commit;
        for (const nic::Observation& entry : bench.entries()) {
            const bool write = entry.kind == nic::Observed::write;
            if (entry.kind == nic::Observed::config_read && entry.address == 0) {
                now->push_back({entry.value});
            } else if (entry.kind == nic::Observed::config_read && entry.address == 4) {
                now->back().push_back(entry.value);
            } else if (write && entry.address == spec::reg(REG_TBL_CTL) && entry.value == 2) {
                now = &reads.before_answer;
            } else if (write && entry.address == spec::reg(REG_CC_DONE)) {
                now = &reads.after_answer;
            }
        }
        finish(driver, 1);
        return reads;
    }
    static void expect_all(const std::vector<Values>& reads, const Values& expected,
                           std::string_view when) {
        EXPECT_FALSE(reads.empty()) << when;
        for (const Values& read : reads) {
            EXPECT_EQ(read, expected) << when;
        }
    }
};

TEST_F(W_CTL_12, HostReadsOneAddressOrTheOther) {
    const Reads reads = reads_around(set_address(kA), kOk);
    expect_all(reads.before_commit, {0x43494E02, 0x00010100}, "before COMMIT");
    expect_all(reads.before_answer, {0x33221102, 0x00015544}, "before CC_DONE");
    expect_all(reads.after_answer, {0x33221102, 0x00015544}, "after CC_DONE");
}

TEST_F(W_CTL_12, NeighborMulticastAddress) {
    const Reads reads = reads_around(from_hex("01 01 01 00 5e 00 00 01"), kErr);
    expect_all(reads.before_commit, {0x43494E02, 0x00010100}, "before the answer");
    expect_all(reads.after_answer, {0x43494E02, 0x00010100}, "after the answer");
}

class W_CTL_13 : public CommandRow {
  protected:
    void expect_limits(nic::Profile profile, std::uint8_t pairs) {
        Driver driver{{.options = {}, .profile = profile}};
        const auto beyond = static_cast<std::uint8_t>(pairs + 1);
        driver.expect_accepted({4, 0, 1, 0}, "1");
        driver.expect_words({{SET_PAIRS, 1}});
        driver.expect_accepted({4, 0, pairs, 0}, "P");
        driver.expect_words({{SET_PAIRS, pairs}});
        driver.expect_rejected({4, 0, 0, 0}, "0");
        driver.expect_rejected({4, 0, beyond, 0}, "P + 1");
        driver.expect_rejected({4, 0, 0, 1}, "256");
        finish(driver, 5);
    }
};

TEST_F(W_CTL_13, Limits) { expect_limits(nic::Profile::primary, 4); }
TEST_F(W_CTL_13, LimitsSmall) { expect_limits(nic::Profile::small, 2); }
TEST_F(W_CTL_13, NeighborBetween) {
    Driver driver;
    driver.expect_accepted({4, 0, 2, 0}, "2");
    driver.expect_words({{SET_PAIRS, 2}});
    finish(driver, 1);
}

/// A feature and the commands that need it.
struct Needs {
    std::uint32_t feature = 0;
    std::vector<Bytes> commands;
};

std::vector<Needs> commands_by_feature() {
    return {{18, {set_promiscuous(1), set_all_multicast(1), worked_example()}},
            {19, {add_vlan(5), delete_vlan(5)}},
            {23, {set_address(kA)}},
            {53, {coalesce_tx(7, 90), coalesce_rx(7, 90)}},
            {60, {rss_config()}}};
}

class W_CTL_22 : public CommandRow {};

TEST_F(W_CTL_22, WithoutTheFeature) {
    std::size_t answers = 0;
    for (const auto& [feature, commands] : commands_by_feature()) {
        Driver driver{{.features = without_feature(feature), .options = {}}};
        for (const Bytes& command : commands) {
            driver.expect_rejected(command, "without feature " + std::to_string(feature));
        }
        answers += driver.bench().answers().size();
        driver.finish();
    }
    trigger(answers == 9, "nine commands were answered");
}

TEST_F(W_CTL_22, NeighborAllFeatures) {
    Driver driver;
    for (const auto& [feature, commands] : commands_by_feature()) {
        for (const Bytes& command : commands) {
            driver.expect_accepted(command, "with feature " + std::to_string(feature));
        }
    }
    finish(driver, 9);
}

class W_CTL_23 : public CommandRow {};

TEST_F(W_CTL_23, UnknownCodes) {
    std::vector<Bytes> list;
    for (const std::string_view code :
         {"00 02", "01 02", "02 02", "03 00", "04 02", "06 02", "ff ff"}) {
        list.push_back(from_hex(code));
        list.push_back(joined({from_hex(code), zeros(8)}));
    }
    expect_rejected(list);
}

TEST_F(W_CTL_23, NeighborKnownCode) { expect_accepted({joined({{6, 1}, zeros(8)})}); }

class W_CTL_25 : public CommandRow {};

TEST_F(W_CTL_25, EveryQueueOfTheDirection) {
    Driver driver;
    driver.expect_accepted(from_hex("06 00 09 00 00 00 0b 00 00 00"), "TX 9, 11");
    driver.expect_accepted(from_hex("06 01 07 00 00 00 5a 00 00 00"), "RX 7, 90");
    driver.expect_words({{SET_PAIRS, 1}});
    for (const std::uint32_t pair : {0U, 1U, 2U, 3U}) {
        driver.expect_words({{0x060 + (16 * pair), 7},
                             {0x064 + (16 * pair), 90},
                             {0x068 + (16 * pair), 9},
                             {0x06C + (16 * pair), 11}});
    }
    finish(driver, 2);
}

TEST_F(W_CTL_25, NeighborAllPairs) {
    Driver driver;
    driver.prepare({set_pairs(4)});
    driver.expect_accepted(coalesce_tx(9, 11), "TX 9, 11");
    for (const std::uint32_t pair : {0U, 1U, 2U, 3U}) {
        driver.expect_words({{0x068 + (16 * pair), 9}, {0x06C + (16 * pair), 11}});
    }
    finish(driver, 2);
}

TEST_F(W_CTL_25, NeighborLength) {
    expect_rejected({without_last_byte(coalesce_rx(7, 90)), joined({coalesce_rx(7, 90), {0}})});
}

class W_CTL_26 : public CommandRow {};

TEST_F(W_CTL_26, EveryCommandTwice) {
    Driver driver;
    std::vector<Bytes> list = {set_pairs(1)};
    for (const Needs& needs : commands_by_feature()) {
        list.insert(list.end(), needs.commands.begin(), needs.commands.end());
    }
    for (const Bytes& command : list) {
        driver.expect_accepted(command, "the first time");
        const auto bank = driver.bank();
        driver.expect_accepted(command, "the second time");
        EXPECT_EQ(driver.bank(), bank);
    }
    driver.expect_rejected({4, 0, 0, 0}, "0 pairs");
    driver.expect_rejected({4, 0, 0, 0}, "0 pairs again");
    finish(driver, 22);
}

TEST_F(W_CTL_26, NeighborErrorBetweenTwo) {
    Driver driver;
    EXPECT_EQ(driver.commands({add_vlan(5), add_vlan(4096), add_vlan(6)}),
              (Values{kOk, kErr, kOk}));
    driver.expect_words({{SET_VLAN, 0x60}});
    finish(driver, 3);
}

class W_CTL_32 : public CommandRow {};

TEST_F(W_CTL_32, OneByteTooShortOrTooLong) {
    std::vector<Bytes> list;
    for (const std::string_view command : {"01 01 02 11 22 33 44 55", "02 00 01 00", "02 01 01 00",
                                           "04 00 01 00", "06 00 00 00 00 00 00 00 00 00"}) {
        list.push_back(without_last_byte(from_hex(command)));
        list.push_back(joined({from_hex(command), {0}}));
    }
    expect_rejected(list);
}

TEST_F(W_CTL_32, NeighborRightLength) {
    expect_accepted(
        {set_address(kA), add_vlan(1), delete_vlan(1), set_pairs(1), coalesce_tx(0, 0)});
}

class W_CTL_33 : public CommandRow {
  protected:
    /// The seven commands with this high byte in one 16-bit field each.
    static std::vector<Bytes> with_high_byte(std::uint8_t high) {
        const std::uint8_t high_nibble = high == 0 ? 0 : 0x10;
        RssCommand one_entry;
        one_entry.mask = 0;
        // In RSS_CONFIG: mask at 6, unclassified at 8, entry 127 at 264, max_tx_vq at 266.
        return {{2, 0, 0x05, high_nibble},
                {2, 1, 0x05, high_nibble},
                {4, 0, 0x01, high},
                with(rss_config(), 264, {0x00, high}),
                with(rss_config(), 8, {0x00, high}),
                with(rss_config(), 266, {0x01, high}),
                with(rss_config(one_entry), 6, {0x00, high})};
    }
};

TEST_F(W_CTL_33, HighByteCounts) { expect_rejected(with_high_byte(1)); }
TEST_F(W_CTL_33, NeighborHighByteZero) { expect_accepted(with_high_byte(0)); }

class W_CTL_38 : public CommandRow {
  protected:
    /// The numbers of the two commands and the two answers.
    void expect(std::uint32_t before, const Values& numbers, const Values& answers) {
        nic::PowerOn options;
        options.cc_seq = before;
        Driver driver{{.options = options}};
        Values seen;
        for (const Bytes& command : {add_vlan(5), Bytes{0xFF, 0xFF}}) {
            (void)driver.command(command);
            seen.push_back(driver.bench().value(spec::reg(REG_CC_SEQ)).value_or(0xFFFFFFFF));
        }
        EXPECT_EQ(seen, numbers);
        EXPECT_EQ(driver.bench().answers(), answers);
        finish(driver, 2);
    }
};

TEST_F(W_CTL_38, SixteenBitsOfTheNumber) {
    expect(0xFFFF, {0x10000, 0x10001}, {0x00000000, 0x00010001});
}
TEST_F(W_CTL_38, NumberWraps) { expect(0xFFFFFFFF, {0, 1}, {0x00000000, 0x00010001}); }
TEST_F(W_CTL_38, NeighborFirstNumber) { expect(0, {1, 2}, {0x00000001, 0x00010002}); }

class W_CTL_39 : public CommandRow {};

TEST_F(W_CTL_39, DeletesOneOfThree) {
    Driver driver;
    driver.prepare({add_vlan(32), add_vlan(33), add_vlan(34), add_vlan(65)});
    driver.expect_words({{0x204, 0x7}, {0x208, 0x2}});
    driver.expect_accepted(from_hex("02 01 21 00"), "delete 33");
    driver.expect_words({{0x200, 0}, {0x204, 0x5}, {0x208, 0x2}});
    driver.expect_rejected(from_hex("02 01 00 10"), "delete 4,096");
    finish(driver, 6);
}

TEST_F(W_CTL_39, NeighborAddsOneThatIsThere) {
    Driver driver;
    driver.prepare({add_vlan(32), add_vlan(33), add_vlan(34)});
    driver.expect_accepted(from_hex("02 00 21 00"), "add 33");
    driver.expect_words({{0x204, 0x7}});
    finish(driver, 4);
}

class W_CTL_40 : public CommandRow {
  protected:
    static void expect_pairs_of_words(const Driver& driver,
                                      const std::array<std::uint32_t, 4>& words) {
        for (const std::uint32_t pair : {0U, 1U, 2U, 3U}) {
            driver.expect_words({{0x060 + (16 * pair), words[0]},
                                 {0x064 + (16 * pair), words[1]},
                                 {0x068 + (16 * pair), words[2]},
                                 {0x06C + (16 * pair), words[3]}});
        }
    }
};

TEST_F(W_CTL_40, AllFourBytesOfEachValue) {
    Driver driver;
    driver.expect_accepted(from_hex("06 00 04 03 02 01 ff ff ff ff"), "TX");
    expect_pairs_of_words(driver, {0, 0, 0x01020304, 0xFFFFFFFF});
    driver.expect_accepted(from_hex("06 01 08 07 06 05 01 00 00 80"), "RX");
    expect_pairs_of_words(driver, {0x05060708, 0x80000001, 0x01020304, 0xFFFFFFFF});
    finish(driver, 2);
}

TEST_F(W_CTL_40, NeighborZero) {
    Driver driver;
    driver.expect_accepted(joined({{6, 0}, zeros(8)}), "TX");
    driver.expect_accepted(joined({{6, 1}, zeros(8)}), "RX");
    expect_pairs_of_words(driver, {0, 0, 0, 0});
    finish(driver, 2);
}

}  // namespace
}  // namespace directed
