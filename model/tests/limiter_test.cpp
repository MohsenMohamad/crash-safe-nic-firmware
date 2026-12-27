// The token bucket of DEV-08. The expected times are worked out by hand.

#include "model/limiter.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <limits>

namespace nic {
namespace {

constexpr std::uint32_t kFrame = 1'518;

TEST(Bucket, StartsWithTheDepthOfPowerOnAndNoRate) {
    Bucket bucket;
    EXPECT_EQ(bucket.rate(), 0);
    EXPECT_EQ(bucket.depth(), 3'036);
    EXPECT_FALSE(bucket.take(14, 1'000'000));  // It is full only from START on.
    bucket.fill(0);
    EXPECT_TRUE(bucket.take(3'036, 0));
    EXPECT_FALSE(bucket.take(1, 0));
    EXPECT_EQ(bucket.ready_ns(1), NEVER);
}

TEST(Bucket, FrameIsReadyAtTheFirstWholeNanosecond) {
    struct Case {
        std::uint32_t rate;
        std::uint64_t time;
    };
    // 12,144,000,000 millionths of a bit by the rate.
    for (const auto& [rate, time] :
         {Case{.rate = 9'765, .time = 1'243'626}, Case{.rate = 9'766, .time = 1'243'498},
          Case{.rate = 976, .time = 12'442'623}, Case{.rate = 1'000, .time = 12'144'000}}) {
        Bucket bucket;
        bucket.set_rate(rate, 0);
        bucket.fill(100);
        EXPECT_TRUE(bucket.take(2 * kFrame, 100));
        EXPECT_EQ(bucket.ready_ns(kFrame), 100 + time);
        EXPECT_FALSE(bucket.take(kFrame, 100 + time - 1));
        EXPECT_EQ(bucket.ready_ns(kFrame), 100 + time);  // Asking changes nothing.
        EXPECT_TRUE(bucket.take(kFrame, 100 + time));
    }
}

TEST(Bucket, KeepsTheRestOfANanosecond) {
    Bucket bucket;
    bucket.set_rate(9'765, 0);
    bucket.fill(0);
    EXPECT_TRUE(bucket.take(2 * kFrame, 0));
    EXPECT_TRUE(bucket.take(kFrame, 1'243'626));
    // 2 * 12,144,000,000 / 9,765 = 2,487,250.4. Two times the rounded time would be 2,487,252.
    EXPECT_EQ(bucket.ready_ns(kFrame), 2'487'251);
}

TEST(Bucket, NewRateAppliesFromItsWrite) {
    Bucket bucket;
    bucket.set_rate(8'000, 0);  // One byte in 1,000 ns.
    bucket.fill(0);
    EXPECT_TRUE(bucket.take(3'036, 0));
    bucket.set_rate(16'000, 10'000);  // 10 bytes are there.
    EXPECT_EQ(bucket.ready_ns(30), 20'000);
    bucket.set_rate(0, 15'000);  // 20 bytes are there and stay.
    EXPECT_EQ(bucket.ready_ns(21), NEVER);
    EXPECT_TRUE(bucket.take(20, 1'000'000));
}

TEST(Bucket, DepthCutsAndAddsNothing) {
    Bucket bucket;
    bucket.fill(0);
    bucket.set_depth(100, 0);
    bucket.set_depth(200, 0);
    EXPECT_FALSE(bucket.take(101, 0));
    EXPECT_TRUE(bucket.take(100, 0));
    // A frame above the depth never passes, one of exactly the depth does.
    bucket.set_rate(8'000, 0);
    EXPECT_EQ(bucket.ready_ns(201), NEVER);
    EXPECT_EQ(bucket.ready_ns(200), 200'000);
}

TEST(Bucket, LargestNumbersDoNotOverflow) {
    constexpr std::uint32_t kMost = std::numeric_limits<std::uint32_t>::max();
    Bucket bucket;
    bucket.set_depth(kMost, 0);
    bucket.set_rate(kMost, 0);
    EXPECT_FALSE(bucket.take(kMost, 7'999'999));
    EXPECT_TRUE(bucket.take(kMost, 8'000'000));
    EXPECT_TRUE(bucket.take(kMost, NEVER - 1));
}

}  // namespace
}  // namespace nic
