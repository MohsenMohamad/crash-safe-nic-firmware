#include "host/reference/coalescing.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <optional>

#include "host/reference/settings.hpp"

// The model of the coalescing against the numbers of docs/verification/stage-3.md, Part 3.
namespace nic::reference {
namespace {

using Reason = Unreported::Reason;

constexpr Coalescing kFourInAHundred{.packets = 4, .usecs = 100};

/// Uses this many chains at one time, and none of them makes a notification due.
void expect_quiet(Unreported& chains, std::uint64_t now_ns, const Coalescing& setting,
                  std::uint32_t number) {
    for (std::uint32_t i = 0; i < number; ++i) {
        EXPECT_EQ(chains.use(now_ns, setting), std::nullopt);
    }
}

TEST(Unreported, TheLastChainOfTheCountReports) {
    Unreported chains;
    expect_quiet(chains, 0, kFourInAHundred, 3);
    EXPECT_EQ(chains.number(), 3U);
    EXPECT_EQ(chains.use(3'000, kFourInAHundred), Reason::count);
    EXPECT_EQ(chains.number(), 0U);
    EXPECT_EQ(chains.due_ns(kFourInAHundred), std::nullopt);
}

TEST(Unreported, TheTimeCountsFromTheFirstChain) {
    Unreported chains;
    expect_quiet(chains, 0, kFourInAHundred, 1);
    expect_quiet(chains, 60'000, kFourInAHundred, 1);
    EXPECT_EQ(chains.due_ns(kFourInAHundred), 100'000U);
    EXPECT_EQ(chains.report(), 2U);
    expect_quiet(chains, 130'000, kFourInAHundred, 1);
    EXPECT_EQ(chains.due_ns(kFourInAHundred), 230'000U);
}

TEST(Unreported, EitherZeroReportsEachChain) {
    for (const Coalescing off : {Coalescing{.packets = 0, .usecs = 100},
                                 Coalescing{.packets = 4, .usecs = 0}, Coalescing{}}) {
        Unreported chains;
        EXPECT_EQ(chains.use(0, off), Reason::each_chain);
        EXPECT_EQ(chains.use(0, off), Reason::each_chain);
        EXPECT_EQ(chains.due_ns(off), std::nullopt);
    }
}

TEST(Unreported, TheLongestTimeNeeds64Bits) {
    constexpr Coalescing kLongest{.packets = 4, .usecs = 0xFFFFFFFF};
    Unreported chains;
    expect_quiet(chains, 0, kLongest, 1);
    EXPECT_EQ(chains.due_ns(kLongest), 4'294'967'295'000U);
}

TEST(Unreported, ANewSettingCountsAtOnce) {
    Unreported chains;
    EXPECT_EQ(chains.change(0, {}), std::nullopt);
    expect_quiet(chains, 0, kFourInAHundred, 2);
    // Neither the number nor the time is reached, and the time still counts from chain 0.
    EXPECT_EQ(chains.change(50'000, {.packets = 3, .usecs = 60}), std::nullopt);
    EXPECT_EQ(chains.due_ns({.packets = 3, .usecs = 60}), 60'000U);
    EXPECT_EQ(chains.change(50'000, {.packets = 2, .usecs = 60}), Reason::setting);
    EXPECT_EQ(chains.number(), 0U);
    expect_quiet(chains, 50'000, kFourInAHundred, 1);
    EXPECT_EQ(chains.change(110'000, {.packets = 4, .usecs = 60}), Reason::setting);
    expect_quiet(chains, 110'000, kFourInAHundred, 1);
    EXPECT_EQ(chains.change(110'000, {.packets = 0, .usecs = 60}), Reason::setting);
}

TEST(Unreported, AChainOfAQueueThatStopsOnlyCounts) {
    Unreported chains;
    for (std::uint32_t i = 0; i < 5; ++i) {
        chains.use_quietly(i);
    }
    EXPECT_EQ(chains.number(), 5U);
    EXPECT_EQ(chains.report(), 5U);
    EXPECT_EQ(chains.report(), 0U);
}

TEST(Unreported, OnlyARunningTimerExpires) {
    Unreported chains;
    chains.expire(10, kFourInAHundred);
    expect_quiet(chains, 20, kFourInAHundred, 1);
    EXPECT_EQ(chains.due_ns(kFourInAHundred), 100'020U);
    chains.expire(30, {});
    EXPECT_EQ(chains.due_ns(kFourInAHundred), 100'020U);
    chains.expire(40, kFourInAHundred);
    EXPECT_EQ(chains.due_ns(kFourInAHundred), 40U);
    // It ends with the notification.
    EXPECT_EQ(chains.report(), 1U);
    expect_quiet(chains, 50, kFourInAHundred, 1);
    EXPECT_EQ(chains.due_ns(kFourInAHundred), 100'050U);
}

}  // namespace
}  // namespace nic::reference
