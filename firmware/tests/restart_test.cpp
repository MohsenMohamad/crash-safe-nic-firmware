// The CPU stops after each single access of the start sequence and of a pass for
// every event. The next start gets nothing but the registers and the retained RAM.

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <ostream>

#include "firmware/tests/scripted_device.hpp"
#include "interface/registers.h"

namespace {

constexpr std::uint32_t before = 40'000;
constexpr std::uint32_t after = 47'000;

// What an undisturbed firmware leaves behind, whatever the CPU did before.
void expect_recovered(ScriptedDevice& device) {
    ASSERT_TRUE(device.start(0x3C));
    const std::uint32_t count = device.retained(0x0FFC);
    EXPECT_EQ(device.retained(0x0FF8), 0x54524143U);
    EXPECT_EQ(device.retained(0x1000 + ((count - 1) * 8)), after);
    EXPECT_EQ(device.retained(0x1004 + ((count - 1) * 8)), 0x0000FF01U);
    EXPECT_EQ(device.reg(REG_FEAT_OFFER_LOW), 0x00CF0020U);
    EXPECT_EQ(device.reg(REG_FEAT_OFFER_HIGH), 0x10200001U);
    EXPECT_EQ(device.reg(REG_FW_STATE), 1U);
    EXPECT_EQ(device.reg(REG_TIMER_ON), 1U);
    EXPECT_EQ(device.reg(REG_TIMER_CMP), after + 10'000);

    device.settle();
    EXPECT_EQ(device.reg(REG_EV_PENDING), 0U);
    EXPECT_EQ(device.reg(REG_QUEUE_PENDING), 0U);
    EXPECT_EQ(device.reg(REG_ERR_STICKY), 0U);
    EXPECT_EQ(device.reg(REG_HOST_STATUS), device.reg(REG_LINK_STATE));
    // Each record in the trace is complete. Two starts and at most 9 services.
    ASSERT_LE(device.retained(0x0FFC), 11U);
    for (std::uint32_t number = 0; number < device.retained(0x0FFC); number++) {
        const std::uint32_t code = device.retained(0x1004 + (number * 8)) & 0xFFFFU;
        EXPECT_TRUE(code == 0xFF01U || code == 0xFF02U) << "record " << number;
    }
    // Every level was served: the next sweep finds nothing.
    device.set_time(after + 10'000);
    device.raise(EVENT_TIMER);
    EXPECT_EQ(device.settle(), 1);
}

TEST(Restart, AfterEachAccessOfTheStartSequence) {
    std::size_t stops = 0;
    for (std::size_t accesses = 1;; accesses++) {
        SCOPED_TRACE(accesses);
        ScriptedDevice device;
        device.set_time(before);
        device.stop_after(accesses);
        if (device.start()) {
            break;
        }
        stops++;
        // The count is right as soon as the magic is there.
        if (device.retained(0x0FF8) == 0x54524143U) {
            ASSERT_LE(device.retained(0x0FFC), 1U);
        }
        device.set_time(after);
        expect_recovered(device);
    }
    // 7 accesses up to a new trace header, then 9.
    EXPECT_EQ(stops, 16U);
}

struct Handler {
    std::uint32_t event;
    std::size_t accesses;  // By the tables in docs/spec/firmware.md and docs/plan.md.
};

void PrintTo(const Handler& handler, std::ostream* out) { *out << "event " << handler.event; }

class RestartInHandler : public testing::TestWithParam<Handler> {};

TEST_P(RestartInHandler, AfterEachAccess) {
    std::size_t stops = 0;
    for (std::size_t accesses = 1;; accesses++) {
        SCOPED_TRACE(accesses);
        ScriptedDevice device;
        device.set_time(before - 10'000);
        ASSERT_TRUE(device.start());
        device.settle();
        device.set_time(before);
        device.reg(REG_ERR_STICKY) = GetParam().event == EVENT_FATAL ? 1 : 0;
        device.reg(REG_HOST_STATE) = 2;
        device.reg(REG_LINK_STATE) = 0;
        device.reg(REG_CC_STATE) = 0x00040001;
        device.reg(REG_CC_SEQ) = 1;
        device.reg(REG_MB_STATE) = 0x00140001;
        for (std::uint32_t queue = 0; queue < 9; queue++) {
            device.queue_reg(queue, REG_Q_HOST) = 1;
            device.reg(REG_QUEUE_PENDING) |= GetParam().event == EVENT_QUEUE ? 1U << queue : 0;
        }
        device.raise(GetParam().event);
        device.stop_after(accesses);
        if (device.pass()) {
            break;
        }
        stops++;
        device.set_time(after);
        expect_recovered(device);
    }
    EXPECT_EQ(stops, GetParam().accesses);
}

INSTANTIATE_TEST_SUITE_P(Restart, RestartInHandler,
                         testing::Values(Handler{.event = EVENT_FATAL, .accesses = 9},
                                         Handler{.event = EVENT_HOST, .accesses = 8},
                                         Handler{.event = EVENT_QUEUE, .accesses = 23},
                                         Handler{.event = EVENT_CTRL, .accesses = 6},
                                         Handler{.event = EVENT_TABLE, .accesses = 6},
                                         Handler{.event = EVENT_TIMER, .accesses = 35},
                                         Handler{.event = EVENT_MBOX, .accesses = 5},
                                         Handler{.event = EVENT_LINK, .accesses = 10}));

}  // namespace
