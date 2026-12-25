#include "host/random/random.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <span>

namespace nic::random {
namespace {

// From a second implementation of both published algorithms. A change here changes every
// recorded seed.
TEST(Random, GivesThePublishedSequence) {
    Random random{17};
    for (const std::uint64_t value :
         {0xA8722CE678E6E2CAU, 0xB0C58DEFA535F501U, 0xF057B25FFB0BF1B9U, 0xF7ABA65F754FDE47U}) {
        EXPECT_EQ(random.next(), value);
    }
}

TEST(Random, StaysInTheRangeAndReachesItsEnds) {
    Random random{1};
    std::array<std::uint32_t, 5> counts{};
    for (int i = 0; i < 5'000; ++i) {
        ++counts.at(random.between(3, 7) - 3);
    }
    // 1,000 each is expected, with a deviation of about 28.
    EXPECT_TRUE(std::ranges::all_of(
        counts, [](std::uint32_t count) { return count > 850 && count < 1'150; }));
    // 2^64 is no multiple of this end, and the upper half must be reached as well.
    constexpr std::uint64_t kEnd = (std::uint64_t{1} << 63U) + 1;
    bool upper = false;
    for (int i = 0; i < 100; ++i) {
        const std::uint64_t value = random.below(kEnd);
        ASSERT_LT(value, kEnd);
        upper = upper || value > kEnd / 2;
    }
    EXPECT_TRUE(upper);
}

TEST(Random, FollowsTheWeights) {
    Random random{2};
    constexpr std::array<Random::Weighted<int>, 3> kItems = {{
        {.item = 0, .weight = 1},
        {.item = 1, .weight = 0},
        {.item = 2, .weight = 3},
    }};
    std::array<int, 3> counts{};
    for (int i = 0; i < 4'000; ++i) {
        ++counts.at(static_cast<std::size_t>(
            random.weighted(std::span<const Random::Weighted<int>>{kItems})));
    }
    EXPECT_EQ(counts.at(1), 0);
    EXPECT_NEAR(counts.at(2), 3'000, 150);
}

}  // namespace
}  // namespace nic::random
