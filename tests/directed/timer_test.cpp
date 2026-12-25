#include <gtest/gtest.h>

#include <cstdint>

#include "bench.hpp"
#include "interface/firmware_units.h"
#include "interface/registers.h"

// W-LOP-08 and W-LOP-09: the comparison of the timer, DEV-01.
namespace directed {
namespace {

class W_LOP_08 : public Row {};

TEST_F(W_LOP_08, FiresBehindTheWrap) {
    DeviceBench bench{0xFFFFFFF0};
    bench.write(REG_TIMER_CMP, 0x10);
    bench.write(REG_TIMER_ON, 1);
    bench.device().run_until(31'900);
    EXPECT_EQ(bench.read(REG_EV_PENDING), 0xDFU);
    EXPECT_EQ(bench.read(REG_EV_PENDING), 0xFFU);
    trigger(bench.timer_fired(), "the timer fired");
    EXPECT_EQ(bench.read(REG_TIMER_ON), 0U);
    bench.write(REG_EV_PENDING, 1U << EVENT_TIMER);
    bench.device().run_until(1'032'000);
    EXPECT_EQ(bench.read(REG_EV_PENDING), 0xDFU);
    bench.finish();
}

TEST_F(W_LOP_08, NeighborInThePast) {
    DeviceBench bench{0xFFFFFFF0};
    bench.write(REG_TIMER_CMP, 0xFFFFFFEF);
    bench.write(REG_TIMER_ON, 1);
    trigger(bench.timer_fired(), "the timer fired when it was armed");
    EXPECT_EQ(bench.read(REG_EV_PENDING), 0xFFU);
    EXPECT_EQ(bench.read(REG_TIMER_ON), 0U);
    bench.finish();
}

class W_LOP_09 : public Row {};

TEST_F(W_LOP_09, UnitHalfTheRange) {
    EXPECT_FALSE(hal_time_reached(1'000, 0x800003E7));
    EXPECT_FALSE(hal_time_reached(1'000, 0x800003E8));
    EXPECT_FALSE(hal_time_reached(0xFFFFFFFF, 0));
    trigger(true, "differences of -2,147,483,647, -2,147,483,648 and -1");
}

TEST_F(W_LOP_09, NeighborUnitReached) {
    EXPECT_TRUE(hal_time_reached(1'000, 0x800003E9));
    EXPECT_TRUE(hal_time_reached(1'000, 1'000));
    EXPECT_TRUE(hal_time_reached(0, 0xFFFFFFFF));
    trigger(true, "differences of 2,147,483,647, 0 and 1");
}

TEST_F(W_LOP_09, HalfTheRange) {
    for (const std::uint32_t compare : {0x800003E7U, 0x800003E8U}) {
        DeviceBench bench{1'000};
        bench.write(REG_TIMER_CMP, compare);
        bench.write(REG_TIMER_ON, 1);
        bench.device().run_until(10'000);
        EXPECT_EQ(bench.read(REG_EV_PENDING), 0xDFU);
        EXPECT_EQ(bench.read(REG_TIMER_ON), 1U);
        trigger(!bench.timer_fired(), "the timer is armed and does not fire");
        bench.finish();
    }
}

TEST_F(W_LOP_09, NeighborReached) {
    DeviceBench bench{1'000};
    bench.write(REG_TIMER_CMP, 0x800003E9);
    bench.write(REG_TIMER_ON, 1);
    trigger(bench.timer_fired(), "the timer fired when it was armed");
    EXPECT_EQ(bench.read(REG_EV_PENDING), 0xFFU);
    bench.finish();
}

}  // namespace
}  // namespace directed
