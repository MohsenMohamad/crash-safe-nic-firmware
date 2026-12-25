// The execution of control commands, docs/spec/firmware.md, "Control command
// execution": what each command changes, what a pass accesses, and the two waits.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <ostream>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "firmware/tests/commands.hpp"
#include "firmware/tests/scripted_device.hpp"
#include "interface/registers.h"
#include "interface/settings.h"

namespace {

constexpr std::uint32_t pass_time = 3'000;
constexpr std::array<std::uint8_t, 6> address = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};

struct Profile {
    const char* name;
    std::uint32_t capabilities;
    std::uint32_t pairs;
    std::uint32_t unicast;
    std::uint32_t multicast;
};

constexpr Profile primary = {.name = "Primary",
                             .capabilities = ScriptedDevice::primary,
                             .pairs = 4,
                             .unicast = 16,
                             .multicast = 32};
constexpr Profile small = {.name = "Small",
                           .capabilities = ScriptedDevice::small,
                           .pairs = 2,
                           .unicast = 2,
                           .multicast = 2};

void PrintTo(const Profile& profile, std::ostream* out) { *out << profile.name; }

// Writes these words over those of the bank.
Bank changed(Bank bank, const Bank& words) {
    for (const auto& [offset, value] : words) {
        bank.at(offset) = value;
    }
    return bank;
}

std::vector<std::uint32_t> window_reads(const std::vector<Access>& accesses) {
    std::vector<std::uint32_t> offsets;
    for (const Access& access : accesses) {
        if (access.address >= COMMAND_BASE && access.address < COMMAND_BASE + COMMAND_SIZE) {
            offsets.push_back(access.address - COMMAND_BASE);
        }
    }
    return offsets;
}

class Execution : public testing::TestWithParam<Profile> {
  public:
    Execution() {
        device.reg(REG_FEAT_DRIVER_LOW) = static_cast<std::uint32_t>(offered);
        device.reg(REG_FEAT_DRIVER_HIGH) = static_cast<std::uint32_t>(offered >> 32U);
        restart();
    }

    // An idle firmware behind a complete start.
    void restart() {
        EXPECT_TRUE(device.start());
        device.settle();
        device.set_time(pass_time);
        device.take_accesses();
    }

    // One pass that runs a handler and leaves nothing behind that is illegal.
    std::vector<Access> pass() {
        EXPECT_EQ(device.pass(), true);
        EXPECT_FALSE(device.is_transaction_open());
        EXPECT_EQ(device.reg(REG_ERR_STICKY), 0U);
        EXPECT_TRUE(device.faults().empty());
        std::vector<Access> accesses = device.take_accesses();
        EXPECT_LE(accesses.size(), 256U);
        return accesses;
    }

    // Executes a command in one pass. The next one finds the slot empty.
    std::vector<Access> execute(const Command& command, std::uint32_t status,
                                bool truncated = false) {
        const std::size_t before = device.statuses().size();
        device.post(command, truncated);
        std::vector<Access> accesses = pass();
        EXPECT_EQ(device.statuses().size(), before + 1);
        EXPECT_EQ(device.statuses().back(), status);
        const std::vector<Access> empty = pass();
        EXPECT_EQ(empty.size(), 6U);
        EXPECT_EQ(device.pass(), false);
        device.take_accesses();
        return accesses;
    }

    // The words of the two lists, as docs/spec/device-interface.md lays them out.
    [[nodiscard]] Bank filters(std::uint32_t unicast, std::uint32_t multicast) {
        Bank words;
        std::uint32_t mode = device.settings().at(SET_RX_MODE) & ~0xCU;
        const auto store = [&](std::uint8_t kind, std::uint32_t count, std::uint32_t size,
                               std::uint32_t count_offset, std::uint32_t table,
                               std::uint32_t overflow) {
            words[count_offset] = count > size ? 0 : count;
            mode |= count > size ? overflow : 0;
            for (std::uint32_t entry = 0; entry < words[count_offset]; entry++) {
                std::uint64_t bytes = 0;
                for (std::uint32_t byte = 0; byte < 6; byte++) {
                    bytes |= std::uint64_t{address_byte(kind, entry, byte)} << (8 * byte);
                }
                words[table + (8 * entry)] = static_cast<std::uint32_t>(bytes);
                words[table + (8 * entry) + 4] = static_cast<std::uint32_t>(bytes >> 32U);
            }
        };
        store(unicast_kind, unicast, GetParam().unicast, SET_UNICAST_COUNT, SET_UNICAST, 4);
        store(multicast_kind, multicast, GetParam().multicast, SET_MULTICAST_COUNT, SET_MULTICAST,
              8);
        words[SET_RX_MODE] = mode;
        return words;
    }

    ScriptedDevice device{GetParam().capabilities};
};

INSTANTIATE_TEST_SUITE_P(Command, Execution, testing::Values(primary, small),
                         [](const testing::TestParamInfo<Profile>& profile) {
                             return profile.param.name;
                         });

TEST_P(Execution, ChangesTheWordsOfTheCommandOnly) {
    constexpr std::uint32_t mode = 0xC0DE0000;
    constexpr std::uint32_t vlans = 0xC0DE0200;
    struct Row {
        Command command;
        Bank words;
    };
    const std::vector<Row> rows = {
        {.command = promisc(1), .words = {{SET_RX_MODE, mode | 1}}},
        {.command = allmulti(1), .words = {{SET_RX_MODE, mode | 3}}},
        {.command = promisc(1), .words = {{SET_RX_MODE, mode | 3}}},
        {.command = promisc(0), .words = {{SET_RX_MODE, mode | 2}}},
        {.command = allmulti(0), .words = {{SET_RX_MODE, mode}}},
        {.command = mac_addr(address),
         .words = {{SET_MAC_LOW, 0x33221102}, {SET_MAC_HIGH, 0x5544}}},
        {.command = vlan_add(0), .words = {{SET_VLAN, vlans | 1}}},
        {.command = vlan_add(31), .words = {{SET_VLAN, vlans | 0x80000001}}},
        {.command = vlan_del(0), .words = {{SET_VLAN, vlans | 0x80000000}}},
        {.command = vlan_add(32), .words = {{SET_VLAN + 4, (vlans + 4) | 1}}},
        {.command = vlan_add(4095), .words = {{SET_VLAN + 0x1FC, 0xC0DE03FC | 0x80000000}}},
        {.command = vlan_del(4094), .words = {{SET_VLAN + 0x1FC, 0xC0DE03FC & ~0x40000000U}}},
        {.command = vq_pairs(GetParam().pairs),
         .words = {{SET_PAIRS, GetParam().pairs}, {SET_RSS, 0}}},
        {.command = vq_pairs(1), .words = {{SET_PAIRS, 1}, {SET_RSS, 0}}},
    };
    for (const Row& row : rows) {
        const Bank expected = changed(device.settings(), row.words);
        execute(row.command, 0);
        EXPECT_EQ(device.settings(), expected) << int{row.command[0]} << "/" << int{row.command[1]};
    }
    EXPECT_EQ(device.reg(REG_TBL_GEN), rows.size());
}

// CTL-15, and one more generation like every OK.
TEST_P(Execution, AddsAPresentVlanAndDeletesAnAbsentOne) {
    execute(vlan_add(100), 0);
    const Bank present = device.settings();
    execute(vlan_add(100), 0);
    EXPECT_EQ(device.settings(), present);
    execute(vlan_del(100), 0);
    const Bank absent = device.settings();
    EXPECT_NE(absent, present);
    execute(vlan_del(100), 0);
    EXPECT_EQ(device.settings(), absent);
    EXPECT_EQ(device.reg(REG_TBL_GEN), 4U);
}

// COA-04: RX queues are even, TX queues odd. PAIRS does not matter.
TEST_P(Execution, SetsCoalescingOfEveryQueueOfOneDirection) {
    execute(vq_pairs(1), 0);
    for (const std::uint32_t direction : {0U, 1U}) {
        Bank words;
        for (std::uint32_t pair = 0; pair < GetParam().pairs; pair++) {
            const std::uint32_t queue = (2 * pair) + direction;
            words[0x060 + (8 * queue)] = 0x01020304;
            words[0x064 + (8 * queue)] = 0xA0B0C0D0;
        }
        const Bank expected = changed(device.settings(), words);
        execute(direction == 0 ? coal_rx(0x01020304, 0xA0B0C0D0) : coal_tx(0x01020304, 0xA0B0C0D0),
                0);
        EXPECT_EQ(device.settings(), expected);
    }
}

// CTL-20 and CTL-21. PAIRS is not among the words, so it stays (also for max_tx_vq 2).
TEST_P(Execution, ReplacesEveryRssFieldTogether) {
    for (std::uint32_t size = 128; size >= 1; size /= 2) {
        Rss fields = rss_table(size, GetParam().pairs);
        fields.hash_types = 0x2A;
        Bank words = {
            {SET_RSS, 1U | (size - 1) << 8U | fields.unclassified << 16U},
            {SET_HASH_TYPES, 0x2A},
        };
        for (std::uint32_t byte = 0; byte < 40; byte++) {
            words[0x020 + (byte / 4 * 4)] |= (0x80 + byte) << (8 * (byte % 4));
        }
        for (std::uint32_t entry = 0; entry < size; entry++) {
            words[0x100 + (entry / 4 * 4)] |= fields.table.at(entry) << (8 * (entry % 4));
        }
        const Bank expected = changed(device.settings(), words);
        execute(rss_config(fields), 0);
        EXPECT_EQ(device.settings(), expected) << size << " entries";
        execute(vq_pairs(2), 0);  // CTL-16
        EXPECT_EQ(device.settings().at(SET_RSS) & 1U, 0U);
    }
}

// CTL-10 to CTL-13 for every length class: the copy of 312 bytes holds 50 addresses, the
// window 681. The second count starts in any word, at both of its possible offsets.
TEST_P(Execution, StoresTheListsThatFit) {
    const std::uint32_t most_unicast = GetParam().unicast;
    const std::uint32_t most_multicast = GetParam().multicast;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> counts = {
        {0, 0},
        {1, 2},
        {most_unicast, most_multicast},
        {most_unicast + 1, most_multicast},
        {most_unicast, most_multicast + 1},
        {most_unicast + 1, most_multicast + 1},
        {0, 681},
        {681, 0},
    };
    for (const std::uint32_t entries : {50U, 51U, 52U, 53U, 680U, 681U}) {
        for (const std::uint32_t few : {0U, 1U, most_unicast, most_unicast + 1, most_multicast - 1,
                                        most_multicast, most_multicast + 1}) {
            counts.emplace_back(few, entries - few);
            counts.emplace_back(entries - few, few);
        }
    }
    for (const auto& [unicast, multicast] : counts) {
        SCOPED_TRACE(testing::Message() << unicast << " and " << multicast);
        const Command command = mac_table(unicast, multicast);
        for (const std::uint32_t mode : {0U, 0xFU}) {
            device.settings().at(SET_RX_MODE) = mode;
            const Bank expected = changed(device.settings(), filters(unicast, multicast));
            const std::vector<Access> accesses = execute(command, 0);
            EXPECT_EQ(device.settings(), expected);

            // CCX-01, and only the entries that are stored if the copy is too small.
            std::vector<bool> needed(command.size(), command.size() <= 312);
            const auto need = [&needed](std::uint32_t begin, std::uint32_t size) {
                std::fill_n(needed.begin() + begin, size, true);
            };
            need(0, 6);
            need(6, unicast <= most_unicast ? 6 * unicast : 0);
            need(6 + (6 * unicast), multicast <= most_multicast ? 4 + (6 * multicast) : 4);
            std::vector<std::uint32_t> words;
            for (std::uint32_t byte = 0; byte < needed.size(); byte++) {
                // Where the second count starts in the middle of a word, the end of the first
                // list comes with it.
                if (needed.at(byte) && (words.empty() || words.back() != byte / 4 * 4)) {
                    words.push_back(byte / 4 * 4);
                }
            }
            EXPECT_EQ(window_reads(accesses), words);
        }
    }
}

// The lengths next to the right one, on both sides of the copy and at the window's end.
TEST_P(Execution, RefusesALongMacTableSetOfTheWrongLength) {
    for (const std::uint32_t entries : {50U, 51U, 60U, 680U, 681U}) {
        for (const std::uint32_t unicast : {0U, 1U, GetParam().unicast, 20U, entries}) {
            const std::uint32_t multicast = entries - unicast;
            for (const int change : {-6, -1, 1, 2, 6}) {
                Command command = mac_table(unicast, multicast);
                command.resize(command.size() + static_cast<std::size_t>(change), 0);
                if (command.size() <= COMMAND_SIZE) {
                    const Bank before = device.settings();
                    const std::vector<Access> accesses = execute(command, 1);
                    EXPECT_EQ(device.settings(), before);
                    EXPECT_EQ(std::ranges::max(window_reads(accesses)) / 4 * 4,
                              std::ranges::max(window_reads(accesses)));
                    EXPECT_LT(std::ranges::max(window_reads(accesses)), command.size());
                }
            }
        }
    }
}

TEST_P(Execution, RefusesCountsOfALongMacTableSetThatWrap) {
    const Command legal = mac_table(3, 60);
    const std::size_t second = 6 + (6 * 3);
    for (const std::uint32_t wrap :
         {0x2AAAAAABU, 0x55555556U, 0x80000000U, 0xAAAAAAABU, 0xD5555555U, 0xFFFFFFFFU, 682U}) {
        for (const std::size_t place : {std::size_t{2}, second}) {
            Command command = legal;
            for (std::uint32_t byte = 0; byte < 4; byte++) {
                command.at(place + byte) = static_cast<std::uint8_t>(wrap >> (8 * byte));
            }
            const Bank before = device.settings();
            execute(command, 1);
            EXPECT_EQ(device.settings(), before);
        }
    }
    execute(legal, 0);
}

// CTL-13. The bytes would be a legal command of 28 bytes.
TEST_P(Execution, EmptiesBothListsForATruncatedMacTableSet) {
    execute(mac_table(1, 2), 0);
    Command command = mac_table(1, 2);
    command.resize(COMMAND_SIZE, 0x5A);
    const Bank expected = changed(device.settings(), filters(1000, 1000));
    execute(command, 0, true);
    EXPECT_EQ(device.settings(), expected);
}

// CTL-01 and CCX-06: neither the bank nor TBL_CTL is touched, and nothing waits.
TEST_P(Execution, AnswersErrWithoutAWrite) {
    device.reg(REG_TBL_OLDEST) = 0xFFFFFFFF;  // An OK would wait.
    Command long_command = promisc(1);
    long_command.resize(COMMAND_SIZE, 0);
    const std::vector<Command> commands = {
        promisc(2),       vlan_add(4096), vq_pairs(GetParam().pairs + 1),
        {3, 0, 0},        {1, 0},         rss_config(rss_table(8, GetParam().pairs + 1)),
        {5, 0xFF, 0, 0},  coal_tx(1, 1),  long_command,
        mac_table(1, 60),
    };
    for (Command command : commands) {
        if (command[0] == 6 || command[0] == 1) {
            command.push_back(0);
        }
        const Bank before = device.settings();
        const std::vector<Access> accesses = execute(command, 1);
        EXPECT_EQ(device.settings(), before);
        for (const Access& access : accesses) {
            EXPECT_NE(access.address, address_of(REG_TBL_CTL));
        }
    }
}

// HIF-02 where ctrl_validate does not decide: a long MAC_TABLE_SET.
TEST_P(Execution, RefusesALongMacTableSetWithoutItsFeatures) {
    for (const std::uint64_t missing : {ctrl_rx, ctrl_vq}) {
        device.reg(REG_FEAT_DRIVER_LOW) = static_cast<std::uint32_t>(offered & ~missing);
        execute(mac_table(1, 60), 1);
        execute(mac_table(1, 2), 1);
        Command command = mac_table(1, 2);
        command.resize(COMMAND_SIZE, 0);
        execute(command, 1, true);
    }
    EXPECT_EQ(device.reg(REG_TBL_GEN), 0U);
}

// The two halves of FEAT_DRIVER are not mixed up.
TEST_P(Execution, FindsTheFeaturesOfTheHighWord) {
    device.reg(REG_FEAT_DRIVER_HIGH) = static_cast<std::uint32_t>(rss >> 32U);
    execute(coal_tx(1, 1), 1);
    execute(rss_config(), 0);
    device.reg(REG_FEAT_DRIVER_HIGH) = static_cast<std::uint32_t>(notf_coal >> 32U);
    execute(coal_tx(1, 1), 0);
    execute(rss_config(), 1);
}

// Steps 1 to 6 of one VLAN_ADD, access by access.
TEST_P(Execution, FollowsTheStepsInOnePass) {
    device.reg(REG_CC_SEQ) = 0xABCD0006;
    device.reg(REG_TBL_GEN) = device.reg(REG_TBL_OLDEST) = 0xFFFFFFFF;
    device.settings().at(SET_VLAN) = 0;
    device.post(vlan_add(5));
    const std::uint32_t record = 4;  // Behind those of the start, FATAL, HOST and LINK.
    const std::vector<Access> expected = {
        reads(REG_EV_PENDING, 1U << EVENT_CTRL),
        reads(REG_TIME_US, pass_time),
        writes(REG_EV_PENDING, 1U << EVENT_CTRL),
        reads(REG_CC_STATE, 0x00040001),
        reads(REG_CC_SEQ, 0xABCD0007),
        {.kind = 'R', .address = COMMAND_BASE, .value = 0x00050002},
        writes_retained(0x1000 + (8 * record), pass_time),
        writes_retained(0x1004 + (8 * record), 0x0200FF04),
        writes_retained(0x0FFC, record + 1),
        reads(REG_FEAT_DRIVER_LOW, 0x00CF0020),
        reads(REG_FEAT_DRIVER_HIGH, 0x10200001),
        reads(REG_TBL_OLDEST, 0xFFFFFFFF),
        reads(REG_TBL_GEN, 0xFFFFFFFF),
        writes(REG_TBL_CTL, 1),
        {.kind = 'R', .address = SETTINGS_BASE + 0x200U, .value = 0},
        writes_settings(SET_VLAN, 0x20),
        writes(REG_TBL_CTL, 2),
        reads(REG_TBL_OLDEST, 0),
        reads(REG_TBL_GEN, 0),
        writes(REG_CC_DONE, 0x00000007),
        writes_retained(0x1000 + (8 * (record + 1)), pass_time),
        writes_retained(0x1004 + (8 * (record + 1)), 0x0000FF05),
        writes_retained(0x0FFC, record + 2),
        writes(REG_WDOG_FEED, 1),
    };
    EXPECT_EQ(pass(), expected);
    // An ERR: the status is in CC_DONE and in the record.
    device.post(vlan_add(4096));
    const std::vector<Access> refused = pass();
    EXPECT_EQ(refused.at(refused.size() - 5), writes(REG_CC_DONE, 0x00010008));
    EXPECT_EQ(refused.at(refused.size() - 3),
              writes_retained(0x1004 + (8 * (record + 3)), 0x0001FF05));
}

// LOP-04, counted by hand. Every other command needs less.
//   3  EV_PENDING, TIME_US and the clear      2  CC_STATE, CC_SEQ
//   6  trace records 4 and 5                  2  FEAT_DRIVER
//   4  the generations, twice                 4  BEGIN, COMMIT, CC_DONE, WDOG_FEED
// These 21 are in every OK. The rest is the copy and the edit.
TEST_P(Execution, CountsTheAccessesOfAPass) {
    struct Row {
        Command command;
        std::size_t copy;
        std::size_t edit;
    };
    const std::uint32_t pairs = GetParam().pairs;
    const std::uint32_t unicast = GetParam().unicast;
    const std::uint32_t multicast = GetParam().multicast;
    // The second list behind a first one that overflows: 4 + 6 * multicast bytes that begin
    // in the middle of a word or not.
    const std::uint32_t tail = 4 + (6 * multicast);
    const std::vector<Row> rows = {
        {.command = promisc(1), .copy = 1, .edit = 2},
        {.command = mac_addr(address), .copy = 2, .edit = 2},
        {.command = vlan_add(1), .copy = 1, .edit = 2},
        {.command = vq_pairs(1), .copy = 1, .edit = 2},
        {.command = coal_rx(1, 1), .copy = 3, .edit = std::size_t{2} * pairs},
        // 309 bytes. RSS, hash types, 10 words of the key and 32 of the table.
        {.command = rss_config(rss_table(128, pairs)), .copy = 78, .edit = 44},
        // Two counts, RX_MODE read and written, two words for each entry.
        {.command = mac_table(unicast, multicast),
         .copy = (10 + (std::size_t{6} * (unicast + multicast)) + 3) / 4,
         .edit = 4 + (std::size_t{2} * (unicast + multicast))},
        {.command = mac_table(60, multicast),
         .copy = 2 + ((std::size_t{2} + tail + 3) / 4),
         .edit = 4 + (std::size_t{2} * multicast)},
        {.command = mac_table(61, multicast),
         .copy = 2 + ((std::size_t{tail} + 3) / 4),
         .edit = 4 + (std::size_t{2} * multicast)},
        {.command = mac_table(50 - multicast, multicast),
         .copy = 78,
         .edit = 4 + (std::size_t{2} * multicast)},
    };
    std::size_t longest = 0;
    for (const Row& row : rows) {
        const std::vector<Access> accesses = execute(row.command, 0);
        EXPECT_EQ(accesses.size(), 21 + row.copy + row.edit) << row.command.size() << " bytes";
        longest = std::max(longest, accesses.size());
    }
    EXPECT_EQ(longest, GetParam().pairs == 4 ? 196U : 143U);
}

// The waits of steps 4 and 5, for the shortest command and for each form that keeps
// something of its own.
class Wait : public Execution {
  public:
    static std::vector<std::pair<Command, bool>> commands() {
        Command truncated = mac_table(1, 1);
        truncated.resize(COMMAND_SIZE, 0);
        const std::uint32_t pairs = GetParam().pairs;
        return {{vlan_add(7), false},
                {rss_config(rss_table(128, pairs)), false},
                {mac_table(GetParam().unicast, GetParam().multicast), false},
                {mac_table(61, GetParam().multicast), false},
                {truncated, true}};
    }

    // CC_STATE while this command is in the slot.
    static std::uint32_t slot_of(const Command& command, bool truncated) {
        return static_cast<std::uint32_t>(command.size()) << 16U | (truncated ? 3U : 1U);
    }

    // The settings after this command, found by an execution that does not wait.
    static Bank result(const Command& command, bool truncated) {
        ScriptedDevice other(GetParam().capabilities);
        other.reg(REG_FEAT_DRIVER_LOW) = static_cast<std::uint32_t>(offered);
        other.reg(REG_FEAT_DRIVER_HIGH) = static_cast<std::uint32_t>(offered >> 32U);
        other.post(command, truncated);
        EXPECT_TRUE(other.start());
        other.settle();
        return other.settings();
    }
};

INSTANTIATE_TEST_SUITE_P(Command, Wait, testing::Values(primary, small),
                         [](const testing::TestParamInfo<Profile>& profile) {
                             return profile.param.name;
                         });

TEST_P(Wait, ForAnOldGenerationBeforeBegin) {
    for (const auto& [command, truncated] : commands()) {
        const Bank expected = result(command, truncated);
        device.settings() = ScriptedDevice(GetParam().capabilities).settings();
        device.reg(REG_TBL_OLDEST) = device.reg(REG_TBL_GEN) - 1;
        const std::size_t done = device.statuses().size();
        const std::uint32_t generation = device.reg(REG_TBL_GEN);
        device.post(command, truncated);
        const std::vector<Access> first = pass();
        EXPECT_EQ(first.at(first.size() - 2), reads(REG_TBL_GEN, generation));

        // CCX-02, and a CTRL pass finds the same command.
        device.raise(EVENT_MBOX);
        device.raise(EVENT_CTRL);
        EXPECT_EQ(pass().size(), 6U);
        EXPECT_EQ(pass().size(), 5U);
        // A TABLE pass that finds nothing new.
        device.raise(EVENT_TABLE);
        EXPECT_EQ(pass().size(), 6U);
        EXPECT_EQ(device.reg(REG_TBL_GEN), generation);

        device.release();
        const std::vector<Access> second = pass();
        // CCX-01 counts the whole execution.
        EXPECT_TRUE(window_reads(second).empty());
        const std::vector<Access> begin = {
            writes(REG_EV_PENDING, 1U << EVENT_TABLE),
            reads(REG_TBL_OLDEST, generation),
            reads(REG_TBL_GEN, generation),
            reads(REG_CC_STATE, slot_of(command, truncated)),
            reads(REG_CC_SEQ, device.reg(REG_CC_SEQ)),
            writes(REG_TBL_CTL, 1),
        };
        EXPECT_TRUE(std::ranges::equal(begin, std::span(second).subspan(2, begin.size())));
        EXPECT_EQ(device.settings(), expected);
        EXPECT_EQ(device.statuses().size(), done + 1);
        EXPECT_EQ(device.statuses().back(), 0U);
        device.settle();
        device.take_accesses();
    }
}

TEST_P(Wait, ForPacketsOfTheOldGenerationAfterCommit) {
    for (const auto& [command, truncated] : commands()) {
        const Bank expected = result(command, truncated);
        device.settings() = ScriptedDevice(GetParam().capabilities).settings();
        const std::size_t done = device.statuses().size();
        const std::uint32_t generation = device.reg(REG_TBL_GEN);
        device.hold();
        device.post(command, truncated);
        const std::vector<Access> first = pass();
        const std::vector<Access> last = {
            writes(REG_TBL_CTL, 2),
            reads(REG_TBL_OLDEST, generation),
            reads(REG_TBL_GEN, generation + 1),
            writes(REG_WDOG_FEED, 1),
        };
        EXPECT_TRUE(std::ranges::equal(last, std::span(first).last(last.size())));
        EXPECT_EQ(device.settings(), expected);
        // The TABLE event of the COMMIT, then one of CTRL. Both find nothing to do.
        EXPECT_EQ(pass().size(), 6U);
        device.raise(EVENT_CTRL);
        EXPECT_EQ(pass().size(), 6U);
        EXPECT_EQ(device.statuses().size(), done);

        device.release();
        const std::vector<Access> second = pass();
        const std::uint32_t number = device.reg(REG_CC_SEQ);
        const std::vector<Access> end = {
            writes(REG_EV_PENDING, 1U << EVENT_TABLE),
            reads(REG_TBL_OLDEST, generation + 1),
            reads(REG_TBL_GEN, generation + 1),
            reads(REG_CC_STATE, slot_of(command, truncated)),
            reads(REG_CC_SEQ, number),
            writes(REG_CC_DONE, number),
        };
        EXPECT_TRUE(std::ranges::equal(end, std::span(second).subspan(2, end.size())));
        EXPECT_EQ(second.size(), 2 + end.size() + 4);  // Record 5 and the watchdog.
        EXPECT_EQ(device.reg(REG_TBL_GEN), generation + 1);
        EXPECT_EQ(device.statuses().size(), done + 1);
        EXPECT_EQ(device.statuses().back(), 0U);
        device.settle();
        device.take_accesses();
    }
}

// Both waits in one execution.
TEST_P(Wait, TwiceInOneExecution) {
    device.reg(REG_TBL_OLDEST) = 0xFFFFFFFF;
    device.post(vlan_add(7));
    pass();
    device.hold();
    device.reg(REG_TBL_OLDEST) = 0;
    device.raise(EVENT_TABLE);
    const std::vector<Access> second = pass();
    EXPECT_EQ(second.at(second.size() - 4), writes(REG_TBL_CTL, 2));
    EXPECT_TRUE(device.statuses().empty());
    pass();
    device.release();
    pass();
    EXPECT_EQ(device.statuses(), std::vector<std::uint32_t>{0});
    EXPECT_EQ(device.settings(), result(vlan_add(7), false));
}

// CCX-03 before BEGIN and before CC_DONE: the slot is empty, or holds another command.
TEST_P(Wait, IsDroppedWhenTheSlotChanges) {
    for (const bool after_commit : {false, true}) {
        for (const bool is_empty : {false, true}) {
            SCOPED_TRACE(testing::Message() << after_commit << is_empty);
            device.reg(REG_TBL_OLDEST) = device.reg(REG_TBL_GEN) - (after_commit ? 0 : 1);
            if (after_commit) {
                device.hold();
            }
            device.post(vlan_add(7));
            pass();
            const std::uint32_t generation = device.reg(REG_TBL_GEN);
            const std::size_t done = device.statuses().size();
            if (is_empty) {
                device.reg(REG_CC_STATE) = 0;
            } else {
                device.post(vlan_add(9));
            }
            // Without the event of CTRL, the TABLE pass finds the change itself.
            device.reg(REG_EV_PENDING) = 0;
            device.release();
            EXPECT_EQ(pass().size(), 8U);
            EXPECT_EQ(device.reg(REG_TBL_GEN), generation);
            EXPECT_EQ(device.statuses().size(), done);
            // Nothing is left of the old command.
            device.raise(EVENT_TABLE);
            EXPECT_EQ(pass().size(), 6U);
            device.raise(EVENT_CTRL);
            pass();
            EXPECT_EQ(device.statuses().size(), done + (is_empty ? 0 : 1));
            device.settle();
            device.take_accesses();
        }
    }
}

// Step 1: another command in the slot ends the wait at once.
TEST_P(Wait, IsDroppedForTheNextCommand) {
    device.hold();
    device.post(vlan_add(7));
    pass();
    device.reg(REG_CC_STATE) = 0;
    device.post(promisc(9));  // An ERR does not wait, whatever the generations are.
    pass();
    EXPECT_EQ(device.statuses(), std::vector<std::uint32_t>{1});
    device.release();
    device.settle();
    EXPECT_EQ(device.statuses().size(), 1U);
    EXPECT_EQ(device.reg(REG_TBL_GEN), 1U);
}

// Two histories that differ only in a finished command end in the same state.
TEST_P(Execution, LeavesNothingOfAFinishedCommandInTheState) {
    std::vector<std::string> states;
    for (const Command& command : {vlan_add(7), mac_table(2, 2), mac_table(60, 2), promisc(2)}) {
        device.retained(0x0FFC) = 0;
        device.reg(REG_CC_SEQ) = 0;
        device.set_time(0);
        restart();
        device.post(command);
        device.settle();
        states.push_back(state_bytes());
        EXPECT_EQ(states.back(), states.front()) << command.size() << " bytes";
    }
}

// A command in the slot at the CPU start is executed without an event of its own.
TEST_P(Execution, RunsACommandThatWaitsAtTheStart) {
    device.post(vlan_add(7));
    restart();
    EXPECT_EQ(device.statuses(), std::vector<std::uint32_t>{0});
}

}  // namespace
