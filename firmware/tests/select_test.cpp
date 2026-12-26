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
        for (const std::uint32_t run : {1U, 2U, 3U, 5U, 0xFFFFFFFFU}) {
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
            for (const std::uint32_t run : {4U, 8U, 0xFFFFFFFCU, 0U}) {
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
        device.after_access([this](const Access& access) {
            if (access.kind == 'W' && access.address == address_of(REG_EV_PENDING)) {
                served.push_back(static_cast<std::uint32_t>(__builtin_ctz(access.value)));
            }
        });
    }

    // Runs 1 to 8 serve what is pending after a start. Run 8 rotates and serves LINK.
    void settle() {
        EXPECT_EQ(device.settle(), 8);
        EXPECT_EQ(served.back(), EVENT_LINK);
        served.clear();
    }

    ScriptedDevice device;
    std::vector<std::uint32_t> served;
};

TEST_F(Rotation, BeginsWithFatal) {
    // Run 4 is the first rotating pass. Later ones would serve HOST after FATAL.
    for (int run = 1; run <= 4; run++) {
        device.raise(EVENT_FATAL);
        device.raise(EVENT_HOST);
        EXPECT_EQ(device.pass(), true);
    }
    EXPECT_EQ(served.back(), EVENT_FATAL);
}

TEST_F(Rotation, GoesOnBehindTheLastRotatingPass) {
    settle();
    // MBOX and LINK stay pending. Runs 12, 16 and 20 rotate.
    for (int run = 9; run <= 20; run++) {
        device.raise(EVENT_MBOX);
        device.raise(EVENT_LINK);
        EXPECT_EQ(device.pass(), true);
    }
    for (int run = 9; run <= 20; run++) {
        const std::uint32_t expected = run == 16 ? EVENT_LINK : EVENT_MBOX;
        EXPECT_EQ(served.at(static_cast<std::size_t>(run) - 9), expected) << "run " << run;
    }
}

TEST_F(Rotation, DoesNotCountIdlePasses) {
    settle();
    // Not a multiple of 4, which would leave the rotation where it is.
    for (int pass = 0; pass < 101; pass++) {
        EXPECT_EQ(device.pass(), false);
    }
    // Run 12 serves MBOX whatever is counted. Run 16 is the first that differs.
    for (int run = 9; run <= 16; run++) {
        device.raise(EVENT_MBOX);
        device.raise(EVENT_LINK);
        EXPECT_EQ(device.pass(), true);
    }
    EXPECT_EQ(served.back(), EVENT_LINK);
}

TEST_F(Rotation, CountsFromZeroAfterEveryCpuStart) {
    settle();
    for (int run = 0; run < 5; run++) {
        device.raise(EVENT_MBOX);
        EXPECT_EQ(device.pass(), true);
    }
    ASSERT_TRUE(device.start());
    settle();
    for (int run = 9; run <= 16; run++) {
        device.raise(EVENT_MBOX);
        device.raise(EVENT_LINK);
        EXPECT_EQ(device.pass(), true);
    }
    EXPECT_EQ(served.at(12 - 9), EVENT_MBOX);
    EXPECT_EQ(served.at(16 - 9), EVENT_LINK);
}

// LOP-02: at most 8 * 4 passes. Every bit is set again right after its clear.
TEST_F(Rotation, ServesEveryEventWithin32PassesUnderFullLoad) {
    settle();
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
    EXPECT_LE(longest, 32);
}

}  // namespace
