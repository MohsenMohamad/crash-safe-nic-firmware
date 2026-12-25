// DEV-01, the two clocks and the order of BEH-01 at one timestamp.

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>

#include "interface/registers.h"
#include "interface/testbench.hpp"
#include "model/tests/recording.hpp"

namespace nic {
namespace {

class Timer : public testing::Test {
  public:
    void power_on(std::uint32_t time_us) {
        recording_.restart();
        device_ = make_device(Profile::small, with_time(time_us), recording_);
        device_->write(at(REG_EV_PENDING), 0xFF);
        device_->write(at(REG_QUEUE_PENDING), 0x1F);
        static_cast<void>(recording_.take());
    }

    /// Takes 200 ns.
    void arm(std::uint32_t compare) const {
        device_->write(at(REG_TIMER_CMP), compare);
        device_->write(at(REG_TIMER_ON), 1);
    }

    [[nodiscard]] static Entries fired(std::uint64_t time_ns) {
        return {level(time_ns, at(REG_TIMER_ON), 0), event(time_ns, EVENT_TIMER)};
    }

    Recording recording_;
    std::unique_ptr<Device> device_;
};

TEST_F(Timer, ClocksCountWholeUnits) {
    power_on(0xFFFFFFFF);
    const auto time_us = [&](std::uint64_t at_ns) {
        device_->run_until(at_ns);
        return device_->read(at(REG_TIME_US));
    };
    EXPECT_EQ(time_us(999), 0xFFFFFFFF);
    device_->run_until(2'000);
    EXPECT_EQ(time_us(2'999), 1);  // 0xFFFFFFFF + 2, modulo 2^32.
    EXPECT_EQ(time_us(3'500), 2);

    // TIME_S counts from power-on, whatever TIME_US starts with.
    device_->run_until(999'999'999);
    EXPECT_EQ(device_->read(at(REG_TIME_S)), 0);
    EXPECT_EQ(device_->read(at(REG_TIME_S)), 1);
}

TEST_F(Timer, SecondsPassTheWrapOfMicroseconds) {
    power_on(0);
    // 2^32 µs are 4,294.967296 s.
    device_->run_until(4'294'967'295'999);
    EXPECT_EQ(device_->read(at(REG_TIME_US)), 0xFFFFFFFF);
    EXPECT_EQ(device_->read(at(REG_TIME_US)), 0);
    EXPECT_EQ(device_->read(at(REG_TIME_S)), 4294);
    device_->run_until(4'295'000'000'000);
    EXPECT_EQ(device_->read(at(REG_TIME_S)), 4295);
}

TEST_F(Timer, FiresOnceAtTheCompareValue) {
    power_on(1'000);
    arm(1'010);
    static_cast<void>(recording_.take());
    device_->run_until(9'999);
    EXPECT_EQ(recording_.take(), Entries{});
    EXPECT_EQ(device_->read(at(REG_TIMER_ON)), 1);  // Ends at 10,099 ns.
    EXPECT_EQ(recording_.take(),
              (Entries{read(9'999, at(REG_TIMER_ON), 1), level(10'000, at(REG_TIMER_ON), 0),
                       event(10'000, EVENT_TIMER)}));
    EXPECT_EQ(device_->read(at(REG_TIMER_ON)), 0);
    device_->run_until(50'000'000);
    EXPECT_EQ(recording_.take(), Entries{read(10'099, at(REG_TIMER_ON), 0)});
}

TEST_F(Timer, FiresWhenArmedLate) {
    power_on(1'000);
    for (const std::uint32_t compare : {1'000U, 999U, 0U, 1'000U - 0x7FFFFFFFU}) {
        const std::uint64_t armed_ns = device_->now_ns() + 100;
        arm(compare);
        EXPECT_EQ(recording_.take(),
                  (Entries{write(armed_ns - 100, at(REG_TIMER_CMP), compare),
                           write(armed_ns, at(REG_TIMER_ON), 1),
                           level(armed_ns, at(REG_TIMER_ON), 0), event(armed_ns, EVENT_TIMER)}));
    }
    EXPECT_LT(device_->now_ns(), 1'000'000);
}

// 2^31 µs ahead is the first value that is not in the past.
TEST_F(Timer, WaitsForTheFarthestCompareValue) {
    power_on(1'000);
    arm(1'000U + 0x80000000U);
    static_cast<void>(recording_.take());
    device_->run_until(1'000'000);
    EXPECT_EQ(recording_.take(), Entries{});
    EXPECT_EQ(device_->read(at(REG_TIMER_ON)), 1);
}

TEST_F(Timer, FiresExactlyAtTheWrap) {
    power_on(0xFFFFFFFD);
    arm(0);
    static_cast<void>(recording_.take());
    device_->run_until(5'000);
    EXPECT_EQ(recording_.take(), fired(3'000));
}

TEST_F(Timer, FiresBeyondTheWrap) {
    power_on(0xFFFFFFFD);
    arm(2);
    static_cast<void>(recording_.take());
    device_->run_until(6'000);
    EXPECT_EQ(recording_.take(), fired(5'000));
}

TEST_F(Timer, CompareValueCanMoveWhileArmed) {
    power_on(100);
    arm(200);
    device_->write(at(REG_TIMER_CMP), 110);  // At 400 ns.
    static_cast<void>(recording_.take());
    device_->run_until(20'000);
    EXPECT_EQ(recording_.take(), fired(10'000));

    arm(200);
    static_cast<void>(recording_.take());
    device_->write(at(REG_TIMER_CMP), 119);  // Now 120, so it is reached at once.
    EXPECT_EQ(recording_.take(),
              (Entries{write(20'200, at(REG_TIMER_CMP), 119), level(20'200, at(REG_TIMER_ON), 0),
                       event(20'200, EVENT_TIMER)}));
}

TEST_F(Timer, OnlyBit0ArmsAndDisarms) {
    power_on(0);
    device_->write(at(REG_TIMER_CMP), 10);
    device_->write(at(REG_TIMER_ON), 0xFFFFFFFE);
    EXPECT_EQ(device_->read(at(REG_TIMER_ON)), 0);
    device_->write(at(REG_TIMER_ON), 0xFFFFFFFF);
    EXPECT_EQ(device_->read(at(REG_TIMER_ON)), 1);
    device_->write(at(REG_TIMER_ON), 0xFFFFFFFE);
    static_cast<void>(recording_.take());
    device_->run_until(20'000);
    EXPECT_EQ(recording_.take(), Entries{});
}

TEST_F(Timer, CpuStartDisarms) {
    power_on(0);
    arm(10);
    device_->restart_cpu(2);
    static_cast<void>(recording_.take());
    device_->run_until(20'000);
    EXPECT_EQ(recording_.take(), Entries{});
}

// The clear at 10,000 ns erases the timer that fired at this time before it.
TEST_F(Timer, ComesBeforeAnAccessAtTheSameTime) {
    power_on(0);
    arm(10);
    device_->run_until(10'000);
    static_cast<void>(recording_.take());
    device_->write(at(REG_EV_PENDING), bit(EVENT_TIMER));
    EXPECT_EQ(recording_.take(),
              (Entries{level(10'000, at(REG_TIMER_ON), 0), event(10'000, EVENT_TIMER),
                       write(10'000, at(REG_EV_PENDING), bit(EVENT_TIMER))}));
    EXPECT_EQ(device_->read(at(REG_EV_PENDING)), 0);
}

// BEH-01: host writes come before timer expiry.
TEST_F(Timer, ComesAfterTheHostAtTheSameTime) {
    power_on(0);
    arm(10);
    static_cast<void>(recording_.take());
    device_->run_until(10'000);
    device_->set_link(false, 0);
    device_->hold_old_generation(true);
    device_->run_until(10'001);
    EXPECT_EQ(recording_.take(),
              (Entries{level(10'000, at(REG_LINK_STATE), 0), event(10'000, EVENT_LINK),
                       level(10'000, at(REG_TBL_OLDEST), 0xFFFFFFFF), event(10'000, EVENT_TABLE),
                       level(10'000, at(REG_TIMER_ON), 0), event(10'000, EVENT_TIMER)}));
}

}  // namespace
}  // namespace nic
