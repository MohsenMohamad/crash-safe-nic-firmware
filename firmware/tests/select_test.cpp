// The two functions of interface/firmware_units.h, and the rotation over passes.

#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

#include "firmware/tests/scripted_device.hpp"
#include "interface/firmware_units.h"
#include "interface/registers.h"

namespace {

constexpr std::uint32_t all_events = 0xFF;

TEST(Select, ServesTheHighestPriorityOutsideARotatingPass) {
    for (std::uint32_t pending = 1; pending <= all_events; pending++) {
        const auto lowest_bit = static_cast<std::uint32_t>(__builtin_ctz(pending));
        for (const std::uint32_t run : {1U, 15U, 17U, 31U, 0xFFFFFFFFU}) {
            EXPECT_EQ(pending_select(pending, run, EVENT_TIMER), lowest_bit) << pending;
        }
    }
}

TEST(Select, ServesTheNextEventInCyclicOrderOnARotatingPass) {
    for (std::uint32_t pending = 1; pending <= all_events; pending++) {
        for (std::uint32_t rotated = 0; rotated < EVENT_COUNT; rotated++) {
            std::uint32_t expected = rotated + 1;
            while ((pending >> (expected % 8) & 1U) == 0) {
                expected++;
            }
            for (const std::uint32_t run : {16U, 32U, 0xFFFFFFF0U, 0U}) {
                EXPECT_EQ(pending_select(pending, run, rotated), expected % 8)
                    << pending << " after " << rotated;
            }
        }
    }
}

TEST(TimeReached, ComparesAcrossTheWrap) {
    EXPECT_TRUE(hal_time_reached(1000, 1000));
    EXPECT_TRUE(hal_time_reached(1001, 1000));
    EXPECT_FALSE(hal_time_reached(999, 1000));
    EXPECT_TRUE(hal_time_reached(5, 0xFFFFFFF0));
    EXPECT_FALSE(hal_time_reached(0xFFFFFFF0, 5));
    EXPECT_TRUE(hal_time_reached(0x80000000 + 999, 1000));
    EXPECT_FALSE(hal_time_reached(0x80000000 + 1000, 1000));
}

// The event that each pass clears, by its bit in EV_PENDING.
class Rotation : public testing::Test {
  public:
    Rotation() {
        EXPECT_TRUE(device.start());
        EXPECT_EQ(device.settle(), 8);
        device.after_access([this](const Access& access) {
            if (access.kind == 'W' && access.address == address_of(REG_EV_PENDING)) {
                served.push_back(static_cast<std::uint32_t>(__builtin_ctz(access.value)));
            }
        });
    }

    ScriptedDevice device;
    std::vector<std::uint32_t> served;
};

TEST_F(Rotation, BeginsWithFatal) {
    // Run 16 is the first rotating pass. Later ones would serve HOST after FATAL.
    for (int run = 9; run <= 16; run++) {
        device.raise(EVENT_FATAL);
        device.raise(EVENT_HOST);
        EXPECT_EQ(device.pass(), true);
    }
    EXPECT_EQ(served.back(), EVENT_FATAL);
}

TEST_F(Rotation, GoesOnBehindTheLastRotatingPass) {
    // Runs 9 to 48. MBOX and LINK stay pending, so runs 16, 32 and 48 rotate.
    for (int run = 9; run <= 48; run++) {
        device.raise(EVENT_MBOX);
        device.raise(EVENT_LINK);
        EXPECT_EQ(device.pass(), true);
    }
    for (int run = 9; run <= 48; run++) {
        const std::uint32_t expected = run == 32 ? EVENT_LINK : EVENT_MBOX;
        EXPECT_EQ(served.at(static_cast<std::size_t>(run) - 9), expected) << "run " << run;
    }
}

TEST_F(Rotation, DoesNotCountIdlePasses) {
    for (int pass = 0; pass < 100; pass++) {
        EXPECT_EQ(device.pass(), false);
    }
    // Run 16 serves MBOX whatever is counted. Run 32 is the first that differs.
    for (int run = 9; run <= 32; run++) {
        device.raise(EVENT_MBOX);
        device.raise(EVENT_LINK);
        EXPECT_EQ(device.pass(), true);
    }
    EXPECT_EQ(served.back(), EVENT_LINK);
}

TEST_F(Rotation, CountsFromZeroAfterEveryCpuStart) {
    for (int run = 0; run < 5; run++) {
        device.raise(EVENT_MBOX);
        EXPECT_EQ(device.pass(), true);
    }
    ASSERT_TRUE(device.start());
    EXPECT_EQ(device.settle(), 8);
    served.clear();
    for (int run = 9; run <= 32; run++) {
        device.raise(EVENT_MBOX);
        device.raise(EVENT_LINK);
        EXPECT_EQ(device.pass(), true);
    }
    EXPECT_EQ(served.at(16 - 9), EVENT_MBOX);
    EXPECT_EQ(served.at(32 - 9), EVENT_LINK);
}

// LOP-02: at most 8 * 16 passes. Every bit is set again right after its clear.
TEST_F(Rotation, ServesEveryEventWithin128PassesUnderFullLoad) {
    for (std::uint32_t event = 0; event < EVENT_COUNT; event++) {
        device.raise(event);
    }
    device.reg(REG_QUEUE_PENDING) = 1;
    std::vector<int> waited(EVENT_COUNT, 0);
    int longest = 0;
    device.after_access([&](const Access& access) {
        if (access.kind != 'W') {
            return;
        }
        std::uint32_t event = EVENT_COUNT;
        if (access.address == address_of(REG_QUEUE_PENDING)) {
            event = EVENT_QUEUE;
            device.raise_queue(0);
        } else if (access.address == address_of(REG_EV_PENDING)) {
            event = static_cast<std::uint32_t>(__builtin_ctz(access.value));
            device.raise(event);
        }
        if (event < EVENT_COUNT) {
            waited.at(event) = 0;
        }
    });
    for (int pass = 0; pass < 2000; pass++) {
        for (int& passes : waited) {
            longest = std::max(longest, ++passes);
        }
        ASSERT_EQ(device.pass(), true);
    }
    EXPECT_LE(longest, 128);
}

}  // namespace
