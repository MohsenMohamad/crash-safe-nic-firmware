#include "host/random/generator.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <set>

#include "host/checks/limits.hpp"
#include "host/random/operation.hpp"
#include "interface/testbench.hpp"

namespace nic::random {
namespace {

constexpr std::array<std::uint64_t, 8> kChangeSet = {17, 31, 53, 71, 97, 131, 193, 257};

// docs/verification/plan.md gives shares for many seeds. Pull requests see eight.
TEST(Generator, ChangeSetHasEachTrait) {
    std::set<std::uint32_t> shares;
    std::array<std::uint32_t, kFamilies> with_family{};
    std::uint32_t near_wrap = 0;
    for (const std::uint64_t seed : kChangeSet) {
        const Generator generator{seed, Profile::primary};
        const Traits& traits = generator.traits();
        shares.insert(traits.illegal_percent);
        near_wrap += traits.near_wrap ? 1 : 0;
        for (std::uint32_t family = 0; family < kFamilies; ++family) {
            with_family.at(family) += traits.has(static_cast<Family>(family)) ? 1 : 0;
        }
    }
    EXPECT_EQ(shares, (std::set<std::uint32_t>{0, 10, 30}));
    EXPECT_GE(near_wrap, 1);
    EXPECT_GE(std::ranges::min(with_family), 6);
}

TEST(Generator, StressSeedReachesEverything) {
    const Generator generator{401, Profile::primary};
    EXPECT_EQ(generator.traits().left_out, 0);
    EXPECT_NE(generator.traits().illegal_percent, 0);
}

TEST(Generator, KeepsTheSharesOverManySeeds) {
    std::uint32_t near_wrap = 0;
    std::uint32_t left_out = 0;
    constexpr std::uint32_t kSeeds = 5'000;
    for (std::uint64_t seed = 0; seed < kSeeds; ++seed) {
        const Generator generator{seed, Profile::primary};
        near_wrap += generator.traits().near_wrap ? 1 : 0;
        left_out += generator.traits().left_out != 0 ? 1 : 0;
    }
    EXPECT_NEAR(near_wrap, 500, 100);
    // Nearly every seed has a subset, and some have everything.
    EXPECT_GT(left_out, kSeeds / 2);
    EXPECT_LT(left_out, kSeeds);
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
