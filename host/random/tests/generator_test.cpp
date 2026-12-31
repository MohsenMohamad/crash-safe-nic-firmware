#include "host/random/generator.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "host/checks/coverage.hpp"
#include "host/checks/limits.hpp"
#include "host/checks/suite.hpp"
#include "host/random/operation.hpp"
#include "host/random/player.hpp"
#include "host/random/tests/flaws.hpp"
#include "host/random/tests/printing.hpp"
#include "interface/testbench.hpp"

namespace nic::random {
namespace {

constexpr std::array<std::uint64_t, 8> kChangeSet = {17, 31, 53, 71, 97, 131, 193, 257};

class Seeds : public testing::TestWithParam<Scope> {
  protected:
    [[nodiscard]] static std::uint32_t families() {
        constexpr std::array kCounts = {kFamiliesWithoutQueues, kFamiliesOfQueues, kFamilies};
        return kCounts.at(std::to_underlying(GetParam()));
    }
};
INSTANTIATE_TEST_SUITE_P(Each, Seeds,
                         testing::Values(Scope::settings, Scope::queues, Scope::coalescing),
                         testing::PrintToStringParamName());

// docs/verification/plan.md gives shares for many seeds. Pull requests see eight.
TEST_P(Seeds, OfTheChangeSetHaveEachTrait) {
    std::set<std::uint32_t> shares;
    std::vector<std::uint32_t> with_family(families());
    std::uint32_t near_wrap = 0;
    for (const std::uint64_t seed : kChangeSet) {
        const Generator generator{seed, Profile::primary, GetParam()};
        const Traits& traits = generator.traits();
        shares.insert(traits.illegal_percent);
        near_wrap += traits.near_wrap ? 1 : 0;
        for (std::uint32_t family = 0; family < families(); ++family) {
            with_family.at(family) += traits.has(static_cast<Family>(family)) ? 1 : 0;
        }
    }
    EXPECT_EQ(shares, (std::set<std::uint32_t>{0, 10, 30}));
    EXPECT_GE(near_wrap, 1);
    EXPECT_GE(std::ranges::min(with_family), 6);
}

TEST_P(Seeds, OfTheStressSetReachEverything) {
    const Generator generator{401, Profile::primary, GetParam()};
    EXPECT_EQ(generator.traits().left_out, 0);
    EXPECT_NE(generator.traits().illegal_percent, 0);
}

TEST_P(Seeds, KeepTheSharesInALargeNumber) {
    std::uint32_t near_wrap = 0;
    std::uint32_t left_out = 0;
    constexpr std::uint32_t kSeeds = 5'000;
    for (std::uint64_t seed = 0; seed < kSeeds; ++seed) {
        const Generator generator{seed, Profile::primary, GetParam()};
        near_wrap += generator.traits().near_wrap ? 1 : 0;
        left_out += generator.traits().left_out != 0 ? 1 : 0;
    }
    EXPECT_NEAR(near_wrap, 500, 100);
    // Nearly every seed has a subset, and some have everything.
    EXPECT_GT(left_out, kSeeds / 2);
    EXPECT_LT(left_out, kSeeds);
}

TEST(Generator, BeginsWithRingsThatADriverCanHave) {
    for (const Profile profile : {Profile::primary, Profile::small}) {
        std::set<std::uint32_t> lengths;
        std::uint32_t near_wrap = 0;
        for (std::uint64_t seed = 0; seed < 100; ++seed) {
            Generator generator{seed, profile, Scope::queues};
            const auto rings = generator.begin().rings;
            ASSERT_TRUE(rings.has_value());
            const RingPlan plan = rings.value_or(RingPlan{});
            lengths.insert(plan.entries);
            ASSERT_LT(plan.base, 0x1'0000);
            ASSERT_TRUE(!generator.traits().near_wrap || plan.base >= 0xFFF0) << seed;
            near_wrap += generator.traits().near_wrap ? 1 : 0;
        }
        EXPECT_GT(near_wrap, 0);
        const std::set<std::uint32_t> small = {4, 8};
        const std::set<std::uint32_t> primary = {4, 8, 16, 32, 64, 128, 256};
        EXPECT_EQ(lengths, profile == Profile::small ? small : primary);
    }
}

TEST(Generator, BeginsWithFeaturesThatADriverCanTake) {
    constexpr std::uint64_t kNeeded = 0x1'0042'0000;
    std::set<std::uint64_t> sets;
    for (const std::uint64_t seed : kChangeSet) {
        Generator generator{seed, Profile::small};
        for (int episode = 0; episode < 50; ++episode) {
            const Beginning beginning = generator.begin();
            ASSERT_TRUE(checks::may_negotiate(beginning.features));
            ASSERT_EQ(beginning.features & kNeeded, kNeeded);
            sets.insert(beginning.features);
            if (generator.traits().near_wrap) {
                const std::uint32_t latest =
                    std::max({beginning.time_us, beginning.tbl_gen, beginning.cc_seq});
                ASSERT_GE(latest, 0U - 16U);
            }
        }
    }
    EXPECT_GT(sets.size(), 32);
}

/// The seed of the stress set has every family. A quarter of the steps of a pull request.
TEST(Generator, ReachesEachBinSoon) {
    Generator generator{401, Profile::small};
    checks::Coverage coverage;
    for (std::uint64_t left = 5'000; left != 0;) {
        const Beginning beginning = generator.begin();
        std::uint64_t length = std::min(left, generator.length());
        left -= length;
        const Played played =
            play({.profile = Profile::small, .make = with(Flaw::none)}, beginning,
                 [&](const checks::Suite& state) {
                     return length-- == 0 ? std::nullopt : std::optional{generator.next(state)};
                 });
        ASSERT_EQ(played.state, State::pass) << played.reason;
        coverage.add(played.coverage);
    }
    EXPECT_EQ(coverage.empty_bins(), std::vector<std::string>{});
}

TEST(Generator, LeavesOutEachFeatureOfACommandInThreeEpisodes) {
    // CTRL_RX, CTRL_VLAN, CTRL_MAC_ADDR, NOTF_COAL and RSS.
    constexpr std::uint64_t kOfCommands = 0x1020'0000'008C'0000;
    for (std::uint64_t seed = 0; seed < 50; ++seed) {
        Generator generator{seed, Profile::primary};
        std::uint64_t left_out = 0;
        for (int episodes = 0; episodes < 3;) {
            const std::uint64_t missing = kOfCommands & ~generator.begin().features;
            left_out |= missing;
            // Some episodes have every feature.
            episodes += missing != 0 ? 1 : 0;
        }
        ASSERT_EQ(left_out, kOfCommands) << seed;
    }
}

}  // namespace
}  // namespace nic::random
