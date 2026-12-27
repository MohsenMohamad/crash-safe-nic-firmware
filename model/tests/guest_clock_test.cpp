// The guest clock of BEH-05 on a machine with a stand-in firmware.

#include "adapter/guest_clock.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <memory>

#include "interface/registers.h"
#include "interface/testbench.hpp"
#include "model/tests/recording.hpp"
#include "model/tests/stand_in.h"

namespace nic {
namespace {

constexpr std::uint64_t kMs = 1'000'000;
constexpr std::uint64_t kWatchdog = 100 * kMs;
constexpr std::uint64_t kMonotonic = 7'000'000'123;  // When the machine is switched on.

class Nothing final : public Scheduler {
  public:
    void before(const Access& /*access*/, Stimulus& /*stimulus*/) noexcept override {}
    void after(const Access& /*access*/, Stimulus& /*stimulus*/) noexcept override {}
};

/// The start sequence of 200 ns clears every event. Each event costs one pass of 100 ns, and
/// then the CPU waits.
class ClockTest : public testing::Test {
  public:
    ClockTest() {
        stand_in_play({.steps = start_.data(), .count = start_.size(), .handled = false},
                      {.steps = pass_.data(), .count = pass_.size(), .handled = false});
        machine_ = make_machine(Profile::small, {}, recording_, scheduler_);
    }

    std::array<stand_in_step, 2> start_{
        stand_in_step{.address = at(REG_EV_PENDING), .value = 0xFF, .write = true},
        stand_in_step{.address = at(REG_QUEUE_PENDING), .value = 0x1F, .write = true}};
    std::array<stand_in_step, 1> pass_{
        stand_in_step{.address = at(REG_EV_PENDING), .value = 0xFF, .write = true}};
    Recording recording_;
    Nothing scheduler_;
    std::unique_ptr<Machine> machine_;
};

TEST_F(ClockTest, MachineFollowsTheClock) {
    const auto clock = make_guest_clock(*machine_, kMonotonic);
    EXPECT_EQ(clock->wake_ns(), kMonotonic);  // The start sequence is due.
    EXPECT_EQ(clock->follow(kMonotonic + (5 * kMs) + 17), 0);
    EXPECT_EQ(machine_->now_ns(), (5 * kMs) + 17);
    EXPECT_EQ(clock->follow(kMonotonic + (5 * kMs) + 18), 0);
    EXPECT_EQ(machine_->now_ns(), (5 * kMs) + 18);
    EXPECT_EQ(clock->follow(kMonotonic), 0);  // It never goes back.
    EXPECT_EQ(machine_->now_ns(), (5 * kMs) + 18);
}

TEST_F(ClockTest, StartsAtThePresentTimeOfTheMachine) {
    machine_->run_until(3 * kMs);
    const auto clock = make_guest_clock(*machine_, kMonotonic);
    EXPECT_EQ(clock->wake_ns(), kMonotonic + kWatchdog - (3 * kMs));
    static_cast<void>(clock->follow(kMonotonic + 10));
    EXPECT_EQ(machine_->now_ns(), (3 * kMs) + 10);
}

/// Whoever sleeps until wake_ns() and then calls follow() has got the event.
TEST_F(ClockTest, WakesForTheNextEvent) {
    const auto clock = make_guest_clock(*machine_, kMonotonic);
    static_cast<void>(clock->follow(kMonotonic + kMs));
    static_cast<void>(machine_->receive(std::array<std::uint8_t, 1>{}, 2 * kMs, 500));
    EXPECT_EQ(clock->wake_ns(), kMonotonic + (2 * kMs));
    static_cast<void>(recording_.take());
    static_cast<void>(clock->follow(kMonotonic + (2 * kMs) - 1));
    EXPECT_EQ(recording_.take(), Entries{});
    static_cast<void>(clock->follow(clock->wake_ns()));
    EXPECT_EQ(recording_.take().size(), 1);
    EXPECT_EQ(clock->wake_ns(), kMonotonic + (2 * kMs) + 500);
}

TEST_F(ClockTest, MachineAheadWaits) {
    const auto clock = make_guest_clock(*machine_, kMonotonic);
    static_cast<void>(clock->follow(kMonotonic + 50));
    EXPECT_EQ(machine_->now_ns(), 200);  // The start sequence is not cut.
    static_cast<void>(clock->follow(kMonotonic + 199));
    EXPECT_EQ(machine_->now_ns(), 200);
    EXPECT_EQ(clock->wake_ns(), kMonotonic + 200);
}

TEST_F(ClockTest, LongestLag) {
    SteppedClock clock{*machine_, kMonotonic};
    EXPECT_EQ(clock.follow(kMonotonic + (100 * kMs)), 0);
    const std::uint64_t now = kMonotonic + (200 * kMs) + 1;
    // The watchdog has restarted the CPU at 100 ms, so the machine is a little ahead.
    const std::uint64_t reached = machine_->now_ns();
    EXPECT_GE(reached, 100 * kMs);
    const std::uint64_t lag = (200 * kMs) + 1 - reached;
    EXPECT_LE(lag, 100 * kMs);
    EXPECT_EQ(clock.cut_lag(now), 0);
    EXPECT_EQ(clock.cut_lag(kMonotonic + reached + (100 * kMs)), 0);
    EXPECT_EQ(clock.cut_lag(kMonotonic + reached + (100 * kMs) + 1), 1);
    // From here on every time is 1 ns less.
    EXPECT_EQ(clock.follow(kMonotonic + reached + (100 * kMs) + 5), 4);
    EXPECT_GE(machine_->now_ns(), reached + (100 * kMs));
}

TEST_F(ClockTest, CutTimeIsLost) {
    machine_->run_until(1'000);
    const auto clock = make_guest_clock(*machine_, kMonotonic);
    EXPECT_EQ(clock->follow(kMonotonic + (400 * kMs)), 300 * kMs);
    const std::uint64_t reached = machine_->now_ns();
    EXPECT_GE(reached, (100 * kMs) + 1'000);
    EXPECT_LT(reached, (101 * kMs));
    EXPECT_EQ(clock->follow(kMonotonic + (410 * kMs)), 0);
    EXPECT_EQ(machine_->now_ns(), (110 * kMs) + 1'000);
}

TEST_F(ClockTest, OneStepIsAtMostOneMillisecond) {
    machine_->run_until(1'000);
    SteppedClock clock{*machine_, kMonotonic};
    const std::uint64_t now = kMonotonic + kMs + 300;
    clock.step(now);
    EXPECT_EQ(machine_->now_ns(), kMs + 1'000);
    EXPECT_TRUE(clock.is_behind(now));
    clock.step(now);
    EXPECT_EQ(machine_->now_ns(), kMs + 1'300);
    EXPECT_FALSE(clock.is_behind(now));
}

}  // namespace
}  // namespace nic
