#include "host/reference/command.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "host/reference/settings.hpp"
#include "tests/directed/traffic.hpp"

// The commands of docs/verification/stage-2.md. Every expected value is written by hand
// from that page and from docs/spec.
namespace {

using directed::from_hex;
using directed::joined;
using directed::mac_table;
using directed::multicast;
using directed::rss_config;
using directed::RssCommand;
using directed::unicast;
using directed::with;
using directed::without_last_byte;
using nic::reference::Fault;
using nic::reference::Kind;
using nic::reference::Limits;
using nic::reference::Model;
using nic::reference::Settings;

using Command = std::vector<std::uint8_t>;

constexpr std::uint64_t kAll = 0x10200001'00CF0020;
constexpr Limits kPrimary{.pairs = 4, .unicast = 16, .multicast = 32};
constexpr Limits kSmall{.pairs = 2, .unicast = 2, .multicast = 2};

/// CRC-32 as zlib has it.
std::uint32_t crc32(const Command& bytes) {
    std::uint32_t crc = 0xFFFFFFFF;
    for (const std::uint8_t byte : bytes) {
        crc ^= byte;
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1U) ^ ((crc & 1U) != 0 ? 0xEDB88320U : 0U);
        }
    }
    return ~crc;
}

Settings reset() { return reset_settings(kPrimary, nic::reference::kFactoryAddress); }

/// Runs the commands one after the other and expects these statuses.
Settings after(const std::vector<Command>& commands, const std::vector<std::uint32_t>& statuses,
               const Limits& limits = kPrimary) {
    Model model{limits};
    std::vector<std::uint32_t> found;
    for (const Command& command : commands) {
        found.push_back(model.post(command, kAll).verdict.status());
        model.complete();
    }
    EXPECT_EQ(found, statuses);
    return model.settings();
}

void expect_rejected(const Command& command, const std::set<Fault>& faults, std::string_view rule,
                     std::uint64_t features = kAll) {
    const auto verdict = judge(command, features, kPrimary);
    EXPECT_EQ(verdict.status(), 1U);
    EXPECT_EQ(verdict.faults, faults);
    EXPECT_EQ(verdict.rule, rule);
}

void expect_accepted(const Command& command, std::string_view rule) {
    const auto verdict = judge(command, kAll, kPrimary);
    EXPECT_EQ(verdict.status(), 0U) << verdict.rule;
    EXPECT_EQ(verdict.rule, rule);
}

RssCommand changed(auto change) {
    RssCommand fields;
    change(fields);
    return fields;
}

struct Frozen {
    std::string_view name;
    Command bytes;
    std::size_t length;
    std::uint32_t crc;
};

/// The tables of the page.
std::vector<Frozen> frozen_commands() {
    const auto rss = [](std::string_view name, std::size_t length, std::uint32_t crc, auto change) {
        return Frozen{name, rss_config(changed(change)), length, crc};
    };
    return {
        {"MT(16, 32)", mac_table(16, 32), 298, 0x2C0B22F0},
        {"MT(17, 32)", mac_table(17, 32), 304, 0x5BB1C405},
        {"MT(2, 2)", mac_table(2, 2), 34, 0x0A46A9B7},
        {"MT(3, 2)", mac_table(3, 2), 40, 0xDEB1FFF7},
        {"MT(0, 32)", mac_table(0, 32), 202, 0x3A7211EE},
        {"MT(0, 33)", mac_table(0, 33), 208, 0x2BF54AEF},
        {"MT(50, 32)", mac_table(50, 32), 502, 0xBD2119D5},
        {"MT(51, 32)", mac_table(51, 32), 508, 0xE0FF2BA4},
        {"MT(52, 32)", mac_table(52, 32), 514, 0x4BD3E376},
        {"MT(51, 0)", mac_table(51, 0), 316, 0xA8510BE8},
        {"MT(681, 0)", mac_table(681, 0), 4096, 0x50D1355A},
        {"MT(682, 0)", mac_table(682, 0), 4102, 0xED9792D3},
        {"R", rss_config(), 309, 0xF2690772},
        rss("mask 0", 55, 0x37E4FF6E,
            [](RssCommand& r) {
                r.mask = 0;
                r.entry = [](std::uint32_t) { return 2; };
            }),
        rss("mask 1", 57, 0xB30D2201, [](RssCommand& r) { r.mask = 1; }),
        rss("mask 63", 181, 0xCAF25CDD, [](RssCommand& r) { r.mask = 63; }),
        rss("mask 2", 59, 0x0D6434E6, [](RssCommand& r) { r.mask = 2; }),
        rss("mask 128", 311, 0x561D6752, [](RssCommand& r) { r.mask = 128; }),
        rss("mask 255", 565, 0xC5F5B49E, [](RssCommand& r) { r.mask = 255; }),
        rss("mask 65535", 53, 0xE95BB705,
            [](RssCommand& r) {
                r.mask = 65535;
                r.entries = 0;
            }),
        rss("max_tx_vq 2", 309, 0xBB703729, [](RssCommand& r) { r.max_tx = 2; }),
        rss("entry 127 is 4", 309, 0x6770E24F,
            [](RssCommand& r) {
                r.max_tx = 2;
                r.entry = [](std::uint32_t i) { return i == 127 ? 4 : i % 4; };
            }),
        rss("types 0x40", 309, 0xC3D5961B, [](RssCommand& r) { r.types = 0x40; }),
        rss("unclassified 4", 309, 0x7357DB41, [](RssCommand& r) { r.unclassified = 4; }),
        rss("max_tx_vq 0", 309, 0x3557DADF, [](RssCommand& r) { r.max_tx = 0; }),
        rss("max_tx_vq 5", 309, 0xB57AF189, [](RssCommand& r) { r.max_tx = 5; }),
        rss("key length 39", 308, 0x84233E27, [](RssCommand& r) { r.key.pop_back(); }),
        rss("key length 41", 310, 0xCDC21274, [](RssCommand& r) { r.key.push_back(0); }),
        rss("unclassified 3, max_tx_vq 1", 309, 0x6448B4A1,
            [](RssCommand& r) {
                r.unclassified = 3;
                r.max_tx = 1;
            }),
        rss("all entries 1", 309, 0xF3E5D707,
            [](RssCommand& r) { r.entry = [](std::uint32_t) { return 1; }; }),
        rss("all entries 0", 309, 0x0684971E,
            [](RssCommand& r) { r.entry = [](std::uint32_t) { return 0; }; }),
        rss("key 01 02", 309, 0x80419DE6, [](RssCommand& r) { r.key = directed::counting_key(); }),
        rss("entry i div 32", 309, 0x71FE88AE,
            [](RssCommand& r) { r.entry = [](std::uint32_t i) { return i / 32; }; }),
        {"Wide", rss_config(directed::wide_table()), 309, 0x3958E289},
    };
}

TEST(FrozenCommands, HaveTheirLengthAndChecksum) {
    for (const Frozen& frozen : frozen_commands()) {
        EXPECT_EQ(frozen.bytes.size(), frozen.length) << frozen.name;
        EXPECT_EQ(crc32(frozen.bytes), frozen.crc) << frozen.name;
    }
}

TEST(FrozenCommands, BeginAsWritten) {
    const Command long_list = mac_table(16, 32);
    EXPECT_EQ(Command(long_list.begin(), long_list.begin() + 18),
              from_hex("01 00 10 00 00 00 02 11 22 33 44 55 02 11 22 33 44 56"));
    EXPECT_EQ(Command(long_list.end() - 6, long_list.end()), from_hex("01 00 5e 00 00 20"));
    const Command rss = rss_config();
    EXPECT_EQ(Command(rss.begin(), rss.begin() + 18),
              from_hex("04 01 3f 00 00 00 7f 00 00 00 00 00 01 00 02 00 03 00"));
    EXPECT_EQ(Command(rss.begin() + 266, rss.begin() + 273), from_hex("04 00 28 6d 5a 56 da"));
    EXPECT_EQ(mac_table({unicast(0)}, {{0x33, 0x33, 0, 0, 0, 1}, multicast(0)}),
              directed::worked_example());
}

TEST(Reference, ReplacesBothLists) {
    const Settings settings =
        after({directed::worked_example(), directed::worked_example()}, {0, 0});
    EXPECT_EQ(settings.unicast, (std::vector{directed::kA}));
    EXPECT_EQ(settings.multicast, (std::vector<nic::reference::Address>{{0x33, 0x33, 0, 0, 0, 1},
                                                                        {1, 0, 0x5E, 0, 0, 1}}));
    EXPECT_FALSE(settings.unicast_overflow);
    EXPECT_FALSE(settings.multicast_overflow);
    expect_rejected(without_last_byte(directed::worked_example()), {Fault::wrong_length}, "CTL-01");
    expect_rejected(joined({directed::worked_example(), {0}}), {Fault::wrong_length}, "CTL-01");
}

TEST(Reference, RejectsCountsThatWrap) {
    const auto example = directed::worked_example();
    // 6 * 0x55555556 is 4 modulo 2^32, so the length is wrong there, too.
    expect_rejected(with(example, 2, {0x56, 0x55, 0x55, 0x55}), {Fault::wrong_length}, "CTL-01");
    expect_rejected(with(example, 12, {2, 0, 0, 0x80}), {Fault::wrapping_count}, "CTL-18");
    expect_rejected(with(example, 2, {1, 0, 0, 0x80}), {Fault::wrapping_count}, "CTL-18");
    expect_rejected(with(with(example, 2, {1, 0, 0, 0x80}), 12, {2, 0, 0, 0x80}),
                    {Fault::wrapping_count}, "CTL-18");
}

TEST(Reference, TurnsAListThatDoesNotFitIntoItsOverflowMode) {
    struct Case {
        Command command;
        std::size_t unicast;
        std::size_t multicast;
        bool unicast_overflow;
        bool multicast_overflow;
        std::string_view rule;
        Limits limits = kPrimary;
    };
    const Command longest = mac_table(682, 0);
    for (const Case& expected :
         std::vector<Case>{{mac_table(0, 0), 0, 0, false, false, "CTL-10"},
                           {mac_table(1, 1), 1, 1, false, false, "CTL-10"},
                           {mac_table(15, 31), 15, 31, false, false, "CTL-10"},
                           {mac_table(16, 32), 16, 32, false, false, "CTL-10"},
                           {mac_table(17, 32), 0, 32, true, false, "CTL-11"},
                           {mac_table(0, 33), 0, 0, false, true, "CTL-12"},
                           {mac_table(17, 33), 0, 0, true, true, "CTL-11"},
                           {mac_table(50, 32), 0, 32, true, false, "CTL-11"},
                           {mac_table(51, 32), 0, 32, true, false, "CTL-11"},
                           {mac_table(52, 32), 0, 32, true, false, "CTL-11"},
                           {mac_table(681, 0), 0, 0, true, false, "CTL-11"},
                           {longest, 0, 0, true, true, "CTL-13"},
                           {with(longest, 2, {1, 0, 0, 0}), 0, 0, true, true, "CTL-13"},
                           {with(longest, 2, {0xFF, 0xFF, 0xFF, 0xFF}), 0, 0, true, true, "CTL-13"},
                           {mac_table(2, 2), 2, 2, false, false, "CTL-10", kSmall},
                           {mac_table(3, 2), 0, 2, true, false, "CTL-11", kSmall}}) {
        const auto verdict = judge(expected.command, kAll, expected.limits);
        EXPECT_TRUE(verdict.ok()) << expected.command.size();
        EXPECT_EQ(verdict.rule, expected.rule) << expected.command.size();
        const Settings found = after({mac_table(2, 2), expected.command}, {0, 0}, expected.limits);
        EXPECT_EQ(found.unicast.size(), expected.unicast);
        EXPECT_EQ(found.multicast.size(), expected.multicast);
        EXPECT_EQ(found.unicast_overflow, expected.unicast_overflow);
        EXPECT_EQ(found.multicast_overflow, expected.multicast_overflow);
    }
}

TEST(Reference, RejectsALongListWithAWrongLength) {
    for (const Command& command : {mac_table(51, 0), mac_table(52, 32)}) {
        expect_rejected(without_last_byte(command), {Fault::wrong_length}, "CTL-01");
        expect_rejected(joined({command, {0}}), {Fault::wrong_length}, "CTL-01");
    }
    expect_rejected(with(mac_table(681, 0), 2, {0xAA, 2, 0, 0}), {Fault::wrong_length}, "CTL-01");
    expect_rejected(with(mac_table(681, 0), 2, {0xFF, 0xFF, 0xFF, 0xFF}), {Fault::wrong_length},
                    "CTL-01");
}

TEST(Reference, KnowsTheWindow) {
    expect_rejected(directed::cut_to(directed::add_vlan(5), 4097), {Fault::wrong_length}, "CTL-13");
    expect_rejected(directed::cut_to(directed::add_vlan(5), 4096), {Fault::wrong_length}, "CTL-01");
    expect_accepted(directed::add_vlan(5), "CTL-15");
}

TEST(Reference, ChecksTheModes) {
    EXPECT_TRUE(after({from_hex("00 00 00"), from_hex("00 00 01")}, {0, 0}).promiscuous);
    EXPECT_TRUE(after({from_hex("00 01 01")}, {0}).all_multicast);
    for (const std::string code : {"00 00 ", "00 01 "}) {
        expect_rejected(from_hex(code + "02"), {Fault::wrong_value}, "CTL-01");
        expect_rejected(from_hex(code + "ff"), {Fault::wrong_value}, "CTL-01");
        expect_rejected(from_hex(code), {Fault::wrong_length}, "CTL-01");
        expect_rejected(from_hex(code + "01 00"), {Fault::wrong_length}, "CTL-01");
    }
}

TEST(Reference, ChangesOneModeOnly) {
    const auto modes = [](const Settings& settings) {
        return std::array{settings.promiscuous, settings.all_multicast, settings.unicast_overflow,
                          settings.multicast_overflow};
    };
    std::vector<Command> commands = {mac_table(17, 33), from_hex("00 00 01"), from_hex("00 01 01")};
    std::vector<std::uint32_t> statuses(3);
    EXPECT_EQ(modes(after(commands, statuses)), (std::array{true, true, true, true}));
    const auto next = [&](const Command& command) {
        commands.push_back(command);
        statuses.push_back(0);
        return modes(after(commands, statuses));
    };
    EXPECT_EQ(next(from_hex("00 00 00")), (std::array{false, true, true, true}));
    EXPECT_EQ(next(from_hex("00 01 00")), (std::array{false, false, true, true}));
    EXPECT_EQ(next(mac_table(0, 33)), (std::array{false, false, false, true}));
    EXPECT_EQ(next(mac_table(0, 0)), (std::array{false, false, false, false}));
    EXPECT_EQ(next(from_hex("00 00 01")), (std::array{true, false, false, false}));
}

TEST(Reference, KeepsASetOfVlans) {
    const Settings settings =
        after({from_hex("02 00 00 00"), from_hex("02 00 21 00"), from_hex("02 00 ff 0f"),
               from_hex("02 00 21 00"), from_hex("02 01 22 00"), from_hex("02 00 00 10"),
               from_hex("02 00 ff ff")},
              {0, 0, 0, 0, 0, 1, 1});
    EXPECT_EQ(settings.vlans, (std::set<std::uint32_t>{0, 33, 4095}));
    const Settings fewer = after({from_hex("02 00 20 00"), from_hex("02 00 21 00"),
                                  from_hex("02 01 21 00"), from_hex("02 01 00 10")},
                                 {0, 0, 0, 1});
    EXPECT_EQ(fewer.vlans, (std::set<std::uint32_t>{32}));
    expect_rejected(from_hex("02 00 05 10"), {Fault::wrong_value}, "CTL-15");
    expect_rejected(from_hex("02 01 05 10"), {Fault::wrong_value}, "CTL-15");
    expect_rejected(from_hex("02 00 01"), {Fault::wrong_length}, "CTL-01");
    expect_rejected(from_hex("02 01 01 00 00"), {Fault::wrong_length}, "CTL-01");
}

TEST(Reference, ChecksTheAddress) {
    EXPECT_EQ(after({directed::set_address(directed::kA)}, {0}).mac, directed::kA);
    EXPECT_EQ(reset().mac, directed::kFactory);
    expect_rejected(from_hex("01 01 01 00 5e 00 00 01"), {Fault::wrong_value}, "CTL-14");
    expect_rejected(from_hex("01 01 02 11 22 33 44"), {Fault::wrong_length}, "CTL-01");
    expect_rejected(from_hex("01 01 02 11 22 33 44 55 00"), {Fault::wrong_length}, "CTL-01");
}

TEST(Reference, ChecksThePairs) {
    const Settings settings = after({rss_config(), directed::set_pairs(4)}, {0, 0});
    EXPECT_EQ(settings.pairs, 4U);
    EXPECT_FALSE(settings.rss) << "CTL-16";
    for (const std::uint16_t pairs : std::vector<std::uint16_t>{0, 5, 256, 0x0101}) {
        expect_rejected(directed::set_pairs(pairs), {Fault::wrong_value}, "CTL-16");
    }
    EXPECT_TRUE(judge(directed::set_pairs(2), kAll, kSmall).ok());
    EXPECT_FALSE(judge(directed::set_pairs(3), kAll, kSmall).ok());
    expect_rejected(from_hex("04 00 01"), {Fault::wrong_length}, "CTL-01");
    expect_rejected(from_hex("04 00 01 00 00"), {Fault::wrong_length}, "CTL-01");
}

TEST(Reference, StoresAnRssConfiguration) {
    const Settings settings = after({directed::set_pairs(1), rss_config()}, {0, 0});
    EXPECT_EQ(settings.pairs, 1U);
    ASSERT_TRUE(settings.rss);
    const auto rss = settings.rss.value_or(nic::reference::Rss{});
    EXPECT_EQ(rss.types.size(), 6U);
    EXPECT_EQ(rss.table.size(), 128U);
    EXPECT_EQ(rss.table.at(127), 3U);
    EXPECT_EQ(rss.unclassified, 0U);
    EXPECT_EQ(rss.key.front(), 0x6D);
    EXPECT_EQ(rss.key.back(), 0xFA);
}

TEST(Reference, AcceptsWhatLinuxSendsAfterAChangeOfThePairs) {
    expect_accepted(rss_config(changed([](RssCommand& r) { r.max_tx = 2; })), "CTL-20");
    expect_accepted(rss_config(changed([](RssCommand& r) {
                        r.unclassified = 3;
                        r.max_tx = 1;
                    })),
                    "CTL-20");
}

TEST(Reference, RejectsEachBadFieldOfAnRssConfiguration) {
    const auto rejected = [](const std::set<Fault>& faults, auto change) {
        expect_rejected(rss_config(changed(change)), faults, "CTL-20");
    };
    const std::set<Fault> value = {Fault::wrong_value};
    rejected(value, [](RssCommand& r) { r.types = 0x40; });
    rejected(value, [](RssCommand& r) { r.types = 0x80000000; });
    rejected(value, [](RssCommand& r) { r.unclassified = 4; });
    rejected(value, [](RssCommand& r) { r.unclassified = 0x0100; });
    rejected(value, [](RssCommand& r) { r.max_tx = 0; });
    rejected(value, [](RssCommand& r) { r.max_tx = 5; });
    rejected(value, [](RssCommand& r) { r.max_tx = 0x0101; });
    rejected(value, [](RssCommand& r) { r.key.pop_back(); });
    rejected(value, [](RssCommand& r) { r.key.push_back(0); });
    for (const std::uint32_t entry : {0U, 127U}) {
        for (const std::uint32_t bad : {4U, 0x0100U}) {
            rejected(value, [&](RssCommand& r) {
                r.entry = [=](std::uint32_t i) { return i == entry ? bad : i % 4; };
            });
        }
    }
    for (const std::uint16_t mask : std::vector<std::uint16_t>{2, 128, 255}) {
        rejected(value, [&](RssCommand& r) { r.mask = mask; });
    }
    rejected({Fault::wrong_value, Fault::wrong_length}, [](RssCommand& r) {
        r.mask = 65535;
        r.entries = 0;
    });
    rejected({Fault::wrong_value, Fault::wrong_length}, [](RssCommand& r) {
        r.mask = 0x0100;
        r.entries = 1;
    });
}

TEST(Reference, ChecksTheLengthOfAnRssConfiguration) {
    expect_rejected(without_last_byte(rss_config()), {Fault::wrong_length}, "CTL-01");
    expect_rejected(joined({rss_config(), {0}}), {Fault::wrong_length}, "CTL-01");
    for (const std::size_t length : {2U, 9U, 10U, 100U, 266U, 268U}) {
        expect_rejected(directed::cut_to(rss_config(), length), {Fault::wrong_length}, "CTL-01");
    }
    for (const std::uint16_t mask : std::vector<std::uint16_t>{0, 1, 3, 7, 15, 31, 63, 127}) {
        expect_accepted(rss_config(changed([&](RssCommand& r) { r.mask = mask; })), "CTL-20");
    }
}

TEST(Reference, KeepsTheTwoDirectionsApart) {
    const Settings settings = after(
        {from_hex("06 00 09 00 00 00 0b 00 00 00"), from_hex("06 01 04 03 02 01 ff ff ff ff")},
        {0, 0});
    ASSERT_EQ(settings.coalescing.size(), 8U);
    for (const auto& [queue, value] : settings.coalescing) {
        EXPECT_EQ(value.packets, queue % 2 == 0 ? 0x01020304U : 9U);
        EXPECT_EQ(value.usecs, queue % 2 == 0 ? 0xFFFFFFFFU : 11U);
    }
    for (const std::string code : {"06 00 ", "06 01 "}) {
        expect_rejected(from_hex(code + "00 00 00 00 00 00 00"), {Fault::wrong_length}, "CTL-01");
        expect_rejected(from_hex(code + "00 00 00 00 00 00 00 00 00"), {Fault::wrong_length},
                        "CTL-01");
    }
}

/// And CTRL_VQ, bit 17, which all of them need.
TEST(Reference, NeedsTheFeatureOfEachCommand) {
    struct Case {
        Command command;
        std::uint32_t bit;
    };
    const std::vector<Case> cases = {{from_hex("00 00 01"), 18},
                                     {from_hex("00 01 01"), 18},
                                     {directed::worked_example(), 18},
                                     {mac_table(682, 0), 18},
                                     {directed::set_address(directed::kA), 23},
                                     {directed::add_vlan(5), 19},
                                     {directed::delete_vlan(5), 19},
                                     {directed::set_pairs(2), 22},
                                     {rss_config(), 60},
                                     {directed::coalesce_tx(7, 90), 53},
                                     {directed::coalesce_rx(7, 90), 53}};
    for (const Case& one : cases) {
        for (const std::uint32_t bit : {5U, 16U, 17U, 18U, 19U, 22U, 23U, 32U, 53U, 60U}) {
            const std::uint64_t features = kAll & ~(std::uint64_t{1} << bit);
            if (bit == one.bit || bit == 17) {
                expect_rejected(one.command, {Fault::missing_feature}, "HIF-02", features);
            } else {
                EXPECT_TRUE(judge(one.command, features, kPrimary).ok()) << bit;
            }
        }
    }
}

TEST(Reference, RejectsUnknownCodes) {
    for (const std::string code : {"00 02", "01 02", "02 02", "04 02", "06 02"}) {
        for (const std::string data : {"", " 00 00 00 00 00 00 00 00"}) {
            expect_rejected(from_hex(code + data), {Fault::unknown_code}, "CTL-01");
            EXPECT_EQ(nic::reference::kind_of(from_hex(code)), Kind::unknown_command);
        }
    }
    for (const std::string code : {"03 00", "05 00", "07 01", "ff ff"}) {
        expect_rejected(from_hex(code), {Fault::unknown_code}, "CTL-01");
        EXPECT_EQ(nic::reference::kind_of(from_hex(code)), Kind::unknown_class);
    }
}

TEST(Reference, KeepsOldAndNewSettingsLegalWhileACommandWaits) {
    Model model{kPrimary};
    EXPECT_EQ(model.legal(), (std::vector{reset()}));
    model.post(directed::add_vlan(5), kAll);
    ASSERT_EQ(model.legal().size(), 2U);
    EXPECT_EQ(model.legal().front(), reset());
    EXPECT_EQ(model.legal().back().vlans, (std::set<std::uint32_t>{5}));
    model.complete();
    ASSERT_EQ(model.legal().size(), 1U);
    EXPECT_EQ(model.settings().vlans, (std::set<std::uint32_t>{5}));
    model.post(directed::add_vlan(4096), kAll);
    EXPECT_EQ(model.legal().size(), 1U) << "a rejected command has one outcome";
    model.complete();
    EXPECT_EQ(model.settings().vlans, (std::set<std::uint32_t>{5}));
}

TEST(Reference, NamesTheFirstDifference) {
    const auto difference = [](auto change) {
        Settings other = reset();
        change(other);
        const auto found = first_difference(reset(), other).value_or(nic::reference::Difference{});
        return std::array{found.field, found.expected, found.actual};
    };
    EXPECT_FALSE(first_difference(reset(), reset()));
    EXPECT_EQ(difference([](Settings& other) { other.pairs = 2; }),
              (std::array<std::string, 3>{"pairs", "1", "2"}));
    EXPECT_EQ(difference([](Settings& other) {
                  other.coalescing[7] = {.packets = 1, .usecs = 2};
              }).front(),
              "coalescing of virtqueue 7");
    EXPECT_EQ(difference([](Settings& other) { other.unicast = {directed::kA}; }).front(),
              "unicast count");
}

}  // namespace
