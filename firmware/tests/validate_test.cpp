// ctrl_validate and ctrl_mac_table_fits of interface/firmware_units.h: each field and
// each length on both sides of its limit, while everything else is legal.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <ostream>
#include <string>
#include <utility>
#include <vector>

#include "firmware/tests/commands.hpp"
#include "interface/firmware_units.h"

namespace {

constexpr std::uint32_t copy_size = 312;
constexpr std::uint32_t window_size = 4096;
constexpr std::array<std::uint8_t, 6> address = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};

// Hands over exactly the bytes that the interface promises, in a block of their own,
// so that AddressSanitizer finds a read behind them.
std::uint32_t validate(const Command& command, std::uint32_t pairs,
                       std::uint64_t features = offered, bool truncated = false) {
    const std::size_t copied = std::min<std::size_t>(command.size(), copy_size);
    const std::vector<std::uint8_t> copy(command.begin(),
                                         command.begin() + static_cast<std::ptrdiff_t>(copied));
    return ctrl_validate(copy.data(), static_cast<std::uint32_t>(command.size()), truncated,
                         features, pairs);
}

struct Row {
    std::string name;
    Command legal;
    std::uint64_t needs;
};

void PrintTo(const Row& row, std::ostream* out) { *out << row.name; }

class EachCommand : public testing::TestWithParam<Row> {};

TEST_P(EachCommand, IsOkWithItsFeaturesOnly) {
    const Row& row = GetParam();
    for (const std::uint32_t pairs : {2U, 4U}) {
        EXPECT_EQ(validate(row.legal, pairs), 0U);
        EXPECT_EQ(validate(row.legal, pairs, row.needs), 0U);
        for (std::uint32_t bit = 0; bit < 64; bit++) {
            const std::uint64_t one = 1ULL << bit;
            const std::uint32_t expected = (row.needs & one) != 0 ? 1 : 0;
            EXPECT_EQ(validate(row.legal, pairs, ~one), expected) << "without bit " << bit;
        }
    }
}

TEST_P(EachCommand, HasOneLength) {
    const Row& row = GetParam();
    for (std::uint32_t length = 2; length <= window_size; length++) {
        const bool is_long_table = row.legal[0] == 1 && row.legal[1] == 0 && length > copy_size;
        if (length == row.legal.size() || is_long_table) {
            continue;
        }
        Command command = row.legal;
        command.resize(length, 0);
        ASSERT_EQ(validate(command, 4), 1U) << length << " bytes";
    }
}

// CTL-13, and HIF-02 for a truncated command.
TEST_P(EachCommand, IsErrIfTruncatedUnlessItIsMacTableSet) {
    const Row& row = GetParam();
    Command command = row.legal;
    command.resize(window_size, 0xFF);
    const std::uint32_t expected = row.legal[0] == 1 && row.legal[1] == 0 ? 0 : 1;
    EXPECT_EQ(validate(command, 4, offered, true), expected);
    EXPECT_EQ(validate(command, 4, offered & ~row.needs, true), 1U);
    EXPECT_EQ(validate(command, 4, offered & ~ctrl_vq, true), 1U);
    EXPECT_EQ(validate(command, 4, offered & ~(row.needs & ~ctrl_vq), true), 1U);
}

INSTANTIATE_TEST_SUITE_P(
    Validate, EachCommand,
    testing::Values(
        Row{.name = "Promisc", .legal = promisc(1), .needs = ctrl_vq | ctrl_rx},
        Row{.name = "Allmulti", .legal = allmulti(1), .needs = ctrl_vq | ctrl_rx},
        Row{.name = "MacTableSet", .legal = mac_table(1, 2), .needs = ctrl_vq | ctrl_rx},
        Row{.name = "MacAddrSet", .legal = mac_addr(address), .needs = ctrl_vq | ctrl_mac_addr},
        Row{.name = "VlanAdd", .legal = vlan_add(5), .needs = ctrl_vq | ctrl_vlan},
        Row{.name = "VlanDel", .legal = vlan_del(5), .needs = ctrl_vq | ctrl_vlan},
        Row{.name = "VqPairsSet", .legal = vq_pairs(2), .needs = ctrl_vq | mq},
        Row{.name = "RssConfig", .legal = rss_config(), .needs = ctrl_vq | rss},
        Row{.name = "CoalTxSet", .legal = coal_tx(1, 2), .needs = ctrl_vq | notf_coal},
        Row{.name = "CoalRxSet", .legal = coal_rx(1, 2), .needs = ctrl_vq | notf_coal}),
    [](const testing::TestParamInfo<Row>& row) { return row.param.name; });

TEST(Validate, RefusesEveryOtherCode) {
    const std::vector<std::pair<std::uint32_t, std::uint32_t>> known = {
        {0, 0}, {0, 1}, {1, 0}, {1, 1}, {2, 0}, {2, 1}, {4, 0}, {4, 1}, {6, 0}, {6, 1}};
    for (std::uint32_t code = 0; code <= 0xFFFF; code++) {
        const std::pair<std::uint32_t, std::uint32_t> pair = {code >> 8U, code & 0xFFU};
        if (std::ranges::find(known, pair) != known.end()) {
            continue;
        }
        // Each length that is right for some command, with data that is legal there.
        for (const std::size_t size : {2U, 3U, 4U, 8U, 10U, 55U}) {
            Command command(size, 0);
            command[0] = static_cast<std::uint8_t>(pair.first);
            command[1] = static_cast<std::uint8_t>(pair.second);
            ASSERT_EQ(validate(command, 4, ~0ULL), 1U) << code << ", " << size << " bytes";
            ASSERT_EQ(validate(command, 4, ~0ULL, true), 1U) << code << ", truncated";
        }
    }
}

// `pairs` is the only number of the hardware that a limit depends on.
class Limits : public testing::TestWithParam<std::uint32_t> {
  public:
    static std::uint32_t with(const Command& command) { return validate(command, GetParam()); }
};

TEST_P(Limits, OfTheShortCommands) {
    for (std::uint32_t value = 0; value <= 0xFF; value++) {
        const auto byte = static_cast<std::uint8_t>(value);
        EXPECT_EQ(with(promisc(byte)), value <= 1 ? 0U : 1U) << value;
        EXPECT_EQ(with(allmulti(byte)), value <= 1 ? 0U : 1U) << value;
        EXPECT_EQ(with({1, 1, byte, 0, 0, 0, 0, 0}), value % 2) << value;
        EXPECT_EQ(with({1, 1, 0, byte, 0xFF, 0xFF, 0xFF, 0xFF}), 0U) << value;
    }
    for (std::uint32_t value = 0; value <= 0xFFFF; value++) {
        ASSERT_EQ(with(vlan_add(value)), value <= 4095 ? 0U : 1U) << value;
        ASSERT_EQ(with(vlan_del(value)), value <= 4095 ? 0U : 1U) << value;
        ASSERT_EQ(with(vq_pairs(value)), value >= 1 && value <= GetParam() ? 0U : 1U) << value;
    }
    EXPECT_EQ(with(coal_tx(0, 0)), 0U);
    EXPECT_EQ(with(coal_rx(0xFFFFFFFF, 0xFFFFFFFF)), 0U);
}

TEST_P(Limits, OfTheFieldsOfRssConfig) {
    const std::uint32_t pairs = GetParam();
    const Rss legal = rss_table(8, pairs);
    ASSERT_EQ(with(rss_config(legal)), 0U);
    for (std::uint32_t bit = 0; bit < 32; bit++) {
        Rss fields = legal;
        fields.hash_types = 1U << bit;
        EXPECT_EQ(with(rss_config(fields)), bit <= 5 ? 0U : 1U) << "hash type bit " << bit;
    }
    for (const std::uint32_t value : {0U, 1U, pairs - 1, pairs, pairs + 1, 0x100U, 0xFFFFU}) {
        Rss fields = legal;
        fields.unclassified = value;
        EXPECT_EQ(with(rss_config(fields)), value < pairs ? 0U : 1U) << value;
        fields = legal;
        fields.max_tx_vq = value;
        EXPECT_EQ(with(rss_config(fields)), value >= 1 && value <= pairs ? 0U : 1U) << value;
        for (std::size_t entry = 0; entry < legal.table.size(); entry++) {
            fields = legal;
            fields.table.at(entry) = value;
            EXPECT_EQ(with(rss_config(fields)), value < pairs ? 0U : 1U) << value;
        }
    }
    for (std::uint32_t value = 0; value <= 0xFF; value++) {
        Rss fields = legal;
        fields.key_length = static_cast<std::uint8_t>(value);
        EXPECT_EQ(with(rss_config(fields)), value == 40 ? 0U : 1U) << value;
        fields.key_bytes = value;  // As long as it says.
        if (value <= 200) {
            EXPECT_EQ(with(rss_config(fields)), value == 40 ? 0U : 1U) << value;
        }
    }
    Rss none = legal;
    none.hash_types = 0;
    EXPECT_EQ(with(rss_config(none)), 0U);
}

TEST_P(Limits, OfTheTableOfRssConfig) {
    const std::uint32_t pairs = GetParam();
    for (std::uint32_t size = 0; size <= 128; size++) {
        // The table is as long as the mask says, so only the mask can be wrong.
        const bool is_power = size != 0 && (size & (size - 1)) == 0;
        Rss fields = rss_table(size, pairs);
        fields.mask &= 0xFFFF;
        EXPECT_EQ(with(rss_config(fields)), is_power ? 0U : 1U) << size;
        if (is_power) {
            fields.table.back() = pairs;
            EXPECT_EQ(with(rss_config(fields)), 1U) << size;
            fields.table.pop_back();
            EXPECT_EQ(with(rss_config(fields)), 1U) << size;
        }
    }
    // 256 is a power of two, but not in the range. 0xFFFF + 1 does not fit 16 bits.
    for (const std::uint32_t mask : {128U, 255U, 0x7FFFU, 0x8000U, 0xFFFFU}) {
        for (const std::uint32_t size : {0U, 1U, 128U}) {
            Rss fields = rss_table(size, pairs);
            fields.mask = mask;
            EXPECT_EQ(with(rss_config(fields)), 1U) << mask << ", " << size << " entries";
        }
    }
}

TEST_P(Limits, OfTheCountsOfMacTableSet) {
    // The worked example of docs/spec/host-interface.md.
    Command example = {1, 0, 1,    0,    0, 0, 0x02, 0x11, 0x22, 0x33, 0x44, 0x55, 2, 0,
                       0, 0, 0x33, 0x33, 0, 0, 0,    1,    1,    0,    0x5E, 0,    0, 1};
    EXPECT_EQ(with(example), 0U);
    example[2] = 0x56;
    example[3] = example[4] = example[5] = 0x55;
    EXPECT_EQ(with(example), 1U);

    // Every pair of counts up to 312 bytes. Each may be more than a table holds.
    for (std::uint32_t entries = 0; entries <= 50; entries++) {
        for (std::uint32_t unicast = 0; unicast <= entries; unicast++) {
            Command command = mac_table(unicast, entries - unicast);
            ASSERT_EQ(with(command), 0U) << unicast << " and " << entries - unicast;
            // The second count one too high, then one too low.
            std::uint8_t& count = command.at(6 + (std::size_t{6} * unicast));
            count++;
            ASSERT_EQ(with(command), 1U) << unicast << " and " << entries - unicast;
            count = static_cast<std::uint8_t>(count - 2);
            ASSERT_EQ(with(command), 1U) << unicast << " and " << entries - unicast;
        }
    }
    // A first count that puts the second one behind the end, by 1 byte and by far.
    for (std::uint32_t length = 6; length <= 60; length++) {
        for (const std::uint32_t count :
             {(length - 6) / 6, (length / 6) + 1, 681U, 682U, 0x2AAAAAAAU, 0x2AAAAAABU, 0x55555556U,
              0x7FFFFFFFU, 0x80000000U, 0xAAAAAAAAU, 0xD5555554U, 0xFFFFFFFEU, 0xFFFFFFFFU}) {
            Command command = {1, 0};
            append32(command, count);
            command.resize(length, 0);
            const bool is_right = length == 10 + (std::size_t{6} * count);
            ASSERT_EQ(with(command), is_right ? 0U : 1U) << count << ", " << length << " bytes";
        }
    }
}

INSTANTIATE_TEST_SUITE_P(Validate, Limits, testing::Values(1U, 2U, 3U, 4U));

TEST(MacTableFits, ComparesWithoutAWrap) {
    std::vector<std::uint64_t> counts;
    for (std::uint64_t count = 0; count <= 20; count++) {
        counts.push_back(count);
        counts.push_back(670 + count);
        // Around each multiple of 2^32 / 6, 6 * count wraps to a small number.
        for (std::uint64_t wraps = 1; wraps <= 6; wraps++) {
            counts.push_back(((wraps << 32U) / 6) + count - 10);
        }
    }
    std::erase_if(counts, [](std::uint64_t count) { return count > 0xFFFFFFFF; });
    for (const std::uint64_t unicast : counts) {
        for (const std::uint64_t multicast : counts) {
            const std::uint64_t right = 8 + (6 * (unicast + multicast));
            // What the length would be after a wrap, and its neighbors.
            for (const std::uint64_t length : {right, right - 1, right + 1, right + 6, right - 6}) {
                const auto data_length = static_cast<std::uint32_t>(length & 0xFFFFFFFF);
                if (data_length <= 4094) {
                    ASSERT_EQ(
                        ctrl_mac_table_fits(static_cast<std::uint32_t>(unicast),
                                            static_cast<std::uint32_t>(multicast), data_length),
                        data_length == right)
                        << unicast << ", " << multicast << ", " << data_length;
                }
            }
        }
    }
}

// Neither length is in the interface. A slot that reports one must do no harm.
TEST(MacTableFits, RefusesALengthThatNoWindowHas) {
    EXPECT_FALSE(ctrl_mac_table_fits(681, 681, 8 + (6 * 1362)));
    EXPECT_FALSE(ctrl_mac_table_fits(0, 0, 0));
}

TEST(Validate, DoesNotReadBehindTheCopyOfALongMacTableSet) {
    EXPECT_EQ(validate(mac_table(52, 0), 4), 1U);
    EXPECT_EQ(validate(mac_table(1, 60), 4), 1U);
}

}  // namespace
