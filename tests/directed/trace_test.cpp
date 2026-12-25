#include <gtest/gtest.h>

#include <cstdint>

#include "bench.hpp"
#include "interface/registers.h"

// W-LOP-16: which events leave a trace record.
namespace directed {
namespace {

class W_LOP_16 : public Row {};

TEST_F(W_LOP_16, OnlyHostAndLink) {
    Bench bench;
    bench.clear_start();
    for (const std::uint32_t event : {EVENT_HOST, EVENT_LINK, EVENT_TIMER, EVENT_TABLE}) {
        bench.raise(event);
        bench.drain();
    }
    trigger(bench.start().events(9, 100) ==
                std::vector<std::uint32_t>{EVENT_HOST, EVENT_LINK, EVENT_TIMER, EVENT_TABLE},
            "runs 9 to 12 serve HOST, LINK, TIMER and TABLE");
    EXPECT_EQ(bench.value(0x40030FFC), 6U);
    EXPECT_EQ(bench.value(0x40031020), bench.run(9).time);
    EXPECT_EQ(bench.value(0x40031024), 0x0001FF02U);
    EXPECT_EQ(bench.value(0x40031028), bench.run(10).time);
    EXPECT_EQ(bench.value(0x4003102C), 0x0007FF02U);
    bench.finish();
}

TEST_F(W_LOP_16, NeighborNoEvent) {
    Bench bench;
    bench.clear_start();
    bench.machine().run_until(9'000'000);
    trigger(bench.start().events(9, 100).empty(), "no run after the clear start");
    EXPECT_EQ(bench.value(0x40030FFC), 4U);
    bench.finish();
}

}  // namespace
}  // namespace directed
