#include "host/checks/coverage.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "card.hpp"
#include "host/checks/check.hpp"
#include "host/checks/judged.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"
#include "play.hpp"
#include "tests/directed/traffic.hpp"

// The bins X-01 and X-03 and the minimum activity: each one is reached by the command or
// the frame of its name, and by nothing else.
namespace rehearsal {
namespace {

using directed::Bytes;
using directed::from_hex;
using directed::joined;
using directed::mac_table;
using directed::rss_config;
using directed::RssCommand;
using directed::with;
using directed::zeros;
using Counts = std::map<std::string, std::uint64_t>;

constexpr std::uint64_t without(std::uint32_t bit) {
    return kAllFeatures & ~(std::uint64_t{1} << bit);
}

struct Case {
    std::string_view bin;
    Bytes command;
    std::uint64_t features = kAllFeatures;
};

/// One command for each of the 39 bins of X-01.
std::vector<Case> cases() {
    RssCommand wrong_type;
    wrong_type.types = 0x40;
    const Bytes mac = from_hex("01 01 02 11 22 33 44 55");
    return {
        {"PROMISC, OK", {0, 0, 1}},
        {"PROMISC, wrong length", {0, 0}},
        {"PROMISC, wrong value", {0, 0, 2}},
        {"PROMISC, missing feature", {0, 0, 1}, without(18)},
        {"ALLMULTI, OK", {0, 1, 1}},
        {"ALLMULTI, wrong length", {0, 1, 1, 1}},
        {"ALLMULTI, wrong value", {0, 1, 2}},
        {"ALLMULTI, missing feature", {0, 1, 0}, without(18)},
        {"MAC_TABLE_SET, OK", mac_table(2, 2)},
        {"MAC_TABLE_SET, wrong length", joined({mac_table(2, 2), {0}})},
        {"MAC_TABLE_SET, wrapping count", with(mac_table(2, 2), 5, {0x80})},
        {"MAC_TABLE_SET, missing feature", mac_table(2, 2), without(18)},
        {"MAC_ADDR_SET, OK", mac},
        {"MAC_ADDR_SET, wrong length", joined({mac, {0}})},
        {"MAC_ADDR_SET, wrong value", with(mac, 2, {3})},
        {"MAC_ADDR_SET, missing feature", mac, without(23)},
        {"VLAN_ADD, OK", {2, 0, 5, 0}},
        {"VLAN_ADD, wrong length", {2, 0, 5}},
        {"VLAN_ADD, wrong value", {2, 0, 0, 0x10}},
        {"VLAN_ADD, missing feature", {2, 0, 5, 0}, without(19)},
        {"VLAN_DEL, OK", {2, 1, 5, 0}},
        {"VLAN_DEL, wrong length", {2, 1, 5}},
        {"VLAN_DEL, wrong value", {2, 1, 0, 0x10}},
        {"VLAN_DEL, missing feature", {2, 1, 5, 0}, without(19)},
        {"VQ_PAIRS_SET, OK", {4, 0, 2, 0}},
        {"VQ_PAIRS_SET, wrong length", {4, 0, 2}},
        {"VQ_PAIRS_SET, wrong value", {4, 0, 0, 0}},
        {"RSS_CONFIG, OK", rss_config()},
        {"RSS_CONFIG, wrong length", joined({rss_config(), {0}})},
        {"RSS_CONFIG, wrong value", rss_config(wrong_type)},
        {"RSS_CONFIG, missing feature", rss_config(), without(60)},
        {"COAL_TX_SET, OK", joined({{6, 0}, zeros(8)})},
        {"COAL_TX_SET, wrong length", joined({{6, 0}, zeros(7)})},
        {"COAL_TX_SET, missing feature", joined({{6, 0}, zeros(8)}), without(53)},
        {"COAL_RX_SET, OK", joined({{6, 1}, zeros(8)})},
        {"COAL_RX_SET, wrong length", joined({{6, 1}, zeros(9)})},
        {"COAL_RX_SET, missing feature", joined({{6, 1}, zeros(8)}), without(53)},
        {"unknown class", {0xFF, 0xFF}},
        {"unknown command", {2, 2}},
    };
}

/// What this command counts, without the bins that stay 0.
Counts counted(const Case& each, nic::Profile profile = nic::Profile::primary) {
    Play play{{}, {}, profile, each.features};
    play.command(each.command);
    EXPECT_EQ(lines_of(play.finish()), "") << each.bin;
    Counts counts;
    for (const auto& [name, count] : play.card().coverage().bins()) {
        if (count != 0) {
            counts[name] = count;
        }
    }
    return counts;
}

TEST(CoverageX01, EachBinHasItsCommand) {
    const std::vector<Case> all = cases();
    EXPECT_EQ(all.size(), 39U);
    for (const Case& each : all) {
        Counts counts = counted(each);
        std::erase_if(counts, [](const auto& bin) { return bin.first.starts_with("X-03"); });
        EXPECT_EQ(counts, (Counts{{"X-01 " + std::string{each.bin}, 1}})) << each.bin;
    }
}

TEST(CoverageX01, TwoFaultsCountNowhere) {
    EXPECT_EQ(counted({.bin = "", .command = {2, 0, 0, 0x10}, .features = without(19)}), Counts{});
}

TEST(CoverageX03, CountsEachListOnItsOwn) {
    const auto fills = [](std::uint32_t unicast, std::uint32_t multicast) {
        Counts counts = counted({.bin = "", .command = mac_table(unicast, multicast)});
        std::erase_if(counts, [](const auto& bin) { return bin.first.starts_with("X-01"); });
        return counts;
    };
    EXPECT_EQ(fills(0, 1), (Counts{{"X-03 unicast, 0", 1}, {"X-03 multicast, 1", 1}}));
    EXPECT_EQ(fills(15, 31),
              (Counts{{"X-03 unicast, capacity - 1", 1}, {"X-03 multicast, capacity - 1", 1}}));
    EXPECT_EQ(fills(16, 32),
              (Counts{{"X-03 unicast, capacity", 1}, {"X-03 multicast, capacity", 1}}));
    EXPECT_EQ(fills(17, 33),
              (Counts{{"X-03 unicast, capacity + 1", 1}, {"X-03 multicast, capacity + 1", 1}}));
    EXPECT_EQ(fills(1, 0), (Counts{{"X-03 unicast, 1", 1}, {"X-03 multicast, 0", 1}}));
    EXPECT_EQ(fills(2, 18), Counts{});
}

TEST(Coverage, CountsCommandsAndFramesOfCleanEpisodesOnly) {
    nic::checks::Coverage total;
    for (const std::string_view defect : {"", "M-52"}) {
        Play play{{.defect = defect}};
        play.command(directed::set_pairs(4));
        play.command({0xFF, 0xFF});
        play.frame(directed::packet(directed::Flow::f3));
        play.frame(directed::plain_frame(directed::kA));
        play.frame({});
        play.frame(directed::tagged(directed::plain_frame(directed::kBroadcast), 7));
        play.card().set_link(false, 0);
        play.frame(directed::plain_frame(directed::kA));
        EXPECT_EQ(play.finish().empty(), defect.empty());
        total.add(play.card().coverage());
    }
    EXPECT_EQ(total.activity(),
              (std::map<std::string, std::uint64_t>{{"accepted commands", 1},
                                                    {"rejected commands", 1},
                                                    {"frames that select a queue pair", 1},
                                                    {"drops with LENGTH", 1},
                                                    {"drops with LINK", 1},
                                                    {"drops with MODE", 1},
                                                    {"drops with VLAN", 1}}));
}

TEST(Coverage, NamesWhatIsMissing) {
    nic::checks::Coverage total;
    EXPECT_EQ(total.empty_bins().size(), 39U + 10U);
    EXPECT_EQ(total.below_minimum().size(), 6U);
    Play play{{}};
    play.command({0, 0, 1});
    EXPECT_EQ(lines_of(play.finish()), "");
    // 2^14 times the counts of one episode.
    total.add(play.card().coverage());
    for (int i = 0; i < 14; ++i) {
        const nic::checks::Coverage half = total;
        total.add(half);
    }
    EXPECT_EQ(total.empty_bins().size(), 38U + 10U);
    EXPECT_FALSE(std::ranges::contains(total.empty_bins(), "X-01 PROMISC, OK"));
    EXPECT_EQ(total.below_minimum(),
              (std::vector<std::string>{"drops with LENGTH", "drops with LINK", "drops with MODE",
                                        "drops with VLAN", "rejected commands"}));
}

TEST(JudgedMachine, NamesWhatTheShutdownLeavesOpen) {
    Play play{{}};
    EXPECT_EQ(play.card().unfinished(), "");
    play.card().post_command(directed::add_vlan(5));
    EXPECT_TRUE(play.card().unfinished().contains("a command in the slot"));
    play.run_for(100'000);
    EXPECT_EQ(play.card().unfinished(), "");
    play.card().receive(directed::plain_frame(directed::kBroadcast), play.card().now_ns(), 50'000);
    play.run_for(1'000);
    EXPECT_EQ(play.card().unfinished(), "a frame in classification");
    play.run_for(100'000);
    play.card().hold_old_generation(true);
    play.run_for(1'000);
    EXPECT_EQ(play.card().unfinished(), "an old generation");
    play.card().hold_old_generation(false);
    play.run_for(100'000);
    play.card().raise_event(EVENT_LINK);
    EXPECT_EQ(play.card().unfinished(), "events LINK");
    EXPECT_EQ(lines_of(play.finish()), "");
}

/// Each call right outside its limits. The rows and `Freedoms` are the neighbors.
TEST(JudgedMachine, RejectsWhatNoHostCanDo) {
    using Call = std::function<void(nic::checks::JudgedMachine&)>;
    const std::vector<std::pair<std::string_view, Call>> calls = {
        {"set_link", [](auto& card) { card.set_link(true, 999'999); }},
        {"post_command", [](auto& card) { card.post_command(Bytes{0}); }},
        {"post_command",
         [](auto& card) {
             card.post_command(directed::add_vlan(5));
             card.post_command(directed::add_vlan(6));
         }},
        {"receive", [](auto& card) { card.receive(zeros(65'536), card.now_ns(), 0); }},
        {"receive", [](auto& card) { card.receive(zeros(60), card.now_ns() - 1, 0); }},
        {"receive", [](auto& card) { card.receive(zeros(60), card.now_ns(), 200'001); }},
        {"raise_event", [](auto& card) { card.raise_event(EVENT_QUEUE); }},
    };
    for (const auto& [name, call] : calls) {
        Play play{{}};
        call(play.card());
        const auto violations = play.finish();
        ASSERT_FALSE(violations.empty()) << name;
        EXPECT_EQ(violations.front().check, nic::checks::CheckId::harness) << name;
        EXPECT_EQ(violations.front().rule, "stimulus") << name;
        EXPECT_EQ(violations.front().field, name);
    }
    for (const std::uint64_t features :
         {kAllFeatures | 1U, without(17), without(22), without(32)}) {
        Play play{{}, {}, nic::Profile::primary, features};
        EXPECT_TRUE(lines_of(play.finish()).contains("stimulus | ")) << features;
    }
}

}  // namespace
}  // namespace rehearsal
