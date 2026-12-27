// The accesses of one pass for each event, docs/spec/firmware.md, "Loop", and the
// handlers of docs/plan.md, "What exists in stage 1".

#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

#include "firmware/tests/scripted_device.hpp"
#include "interface/registers.h"

namespace {

constexpr std::uint32_t pass_time = 3'000;

class Loop : public testing::Test {
  public:
    // An idle firmware behind a complete start at time 0. The start left the
    // records of itself, FATAL, HOST and LINK, so the next one is number 4.
    Loop() {
        EXPECT_TRUE(device.start());
        EXPECT_EQ(device.settle(), 8);
        device.set_time(pass_time);
        device.take_accesses();
    }

    // Runs one pass that serves this event and returns what it did between the
    // two reads at its begin and the watchdog at its end.
    std::vector<Access> serve(std::uint32_t event) {
        const std::uint32_t pending = device.reg(REG_EV_PENDING);
        EXPECT_EQ(device.pass(), true);
        std::vector<Access> accesses = device.take_accesses();
        EXPECT_EQ(accesses.at(0), reads(REG_EV_PENDING, pending));
        EXPECT_EQ(accesses.at(1), reads(REG_TIME_US, device.reg(REG_TIME_US)));
        EXPECT_EQ(accesses.back(), writes(REG_WDOG_FEED, 1));
        EXPECT_EQ(device.reg(REG_EV_PENDING), pending & ~(1U << event));
        return {accesses.begin() + 2, accesses.end() - 1};
    }

    static std::vector<Access> record(std::uint32_t number, std::uint32_t event) {
        return {
            writes_retained(0x1000 + (8 * number), pass_time),
            writes_retained(0x1004 + (8 * number), 0x0000FF02 | event << 16U),
            writes_retained(0x0FFC, number + 1),
        };
    }

    ScriptedDevice device;
};

TEST_F(Loop, IdlePassFeedsTheWatchdogOnly) {
    EXPECT_EQ(device.pass(), false);
    const std::vector<Access> expected = {
        reads(REG_EV_PENDING, 0),
        reads(REG_TIME_US, pass_time),
        writes(REG_WDOG_FEED, 1),
    };
    EXPECT_EQ(device.take_accesses(), expected);
}

TEST_F(Loop, FatalClearsTheBitsItReadAndSweepsEarly) {
    device.reg(REG_ERR_STICKY) = 0x5;
    device.raise(EVENT_FATAL);
    // A new error between the read and the clear must survive.
    device.after_access([this](const Access& access) {
        if (access == reads(REG_ERR_STICKY, 0x5)) {
            device.reg(REG_ERR_STICKY) |= 0x8;
        }
    });
    std::vector<Access> expected = {writes(REG_EV_PENDING, 1U << EVENT_FATAL)};
    expected.append_range(record(4, EVENT_FATAL));
    expected.push_back(reads(REG_ERR_STICKY, 0x5));
    expected.push_back(writes(REG_ERR_STICKY, 0x5));
    EXPECT_EQ(serve(EVENT_FATAL), expected);
    EXPECT_EQ(device.reg(REG_ERR_STICKY), 0x8U);

    // The next pass is the early sweep. It finds the new error, whose bit was lost.
    EXPECT_EQ(device.pass(), true);
    EXPECT_EQ(device.take_accesses().at(2), writes(REG_EV_PENDING, 1U << EVENT_TIMER));
    EXPECT_EQ(device.pass(), true);
    EXPECT_EQ(device.take_accesses().at(2), writes(REG_EV_PENDING, 1U << EVENT_FATAL));
}

TEST_F(Loop, FatalWithoutAnErrorDoesNotSweep) {
    device.raise(EVENT_FATAL);
    std::vector<Access> expected = {writes(REG_EV_PENDING, 1U << EVENT_FATAL)};
    expected.append_range(record(4, EVENT_FATAL));
    expected.push_back(reads(REG_ERR_STICKY, 0));
    EXPECT_EQ(serve(EVENT_FATAL), expected);
    EXPECT_EQ(device.pass(), false);
}

// Without DRIVER_OK, neither the features nor the link rate matter.
TEST_F(Loop, HostReadsItsLevelAndEveryQueue) {
    device.queue_reg(3, REG_Q_HOST) = 1;
    device.raise(EVENT_HOST);
    std::vector<Access> expected = {writes(REG_EV_PENDING, 1U << EVENT_HOST)};
    expected.append_range(record(4, EVENT_HOST));
    expected.push_back(reads(REG_HOST_STATE, 0));
    for (std::uint32_t queue = 0; queue < 9; queue++) {
        expected.push_back(reads_queue(queue, REG_Q_STATE, 0));
        expected.push_back(reads_queue(queue, REG_Q_HOST, queue == 3 ? 1 : 0));
    }
    EXPECT_EQ(serve(EVENT_HOST), expected);
}

TEST_F(Loop, QueueServesThePendingQueuesOnly) {
    device.queue_reg(3, REG_Q_HOST) = 1;
    device.queue_reg(8, REG_Q_STATE) = 4;
    device.raise_queue(3);
    device.raise_queue(8);
    const std::vector<Access> expected = {
        reads(REG_QUEUE_PENDING, 0x108), writes(REG_QUEUE_PENDING, 0x108),
        reads(REG_HOST_STATE, 0),        reads_queue(3, REG_Q_STATE, 0),
        reads_queue(3, REG_Q_HOST, 1),   reads_queue(8, REG_Q_STATE, 4),
        reads_queue(8, REG_Q_HOST, 0),
    };
    EXPECT_EQ(serve(EVENT_QUEUE), expected);
}

// A command in the slot is executed. command_test.cpp has these passes.
TEST_F(Loop, CtrlReadsAnEmptySlotAndItsNumber) {
    device.reg(REG_CC_SEQ) = 7;
    device.raise(EVENT_CTRL);
    const std::vector<Access> expected = {
        writes(REG_EV_PENDING, 1U << EVENT_CTRL),
        reads(REG_CC_STATE, 0),
        reads(REG_CC_SEQ, 7),
    };
    EXPECT_EQ(serve(EVENT_CTRL), expected);
}

TEST_F(Loop, TableReadsBothGenerations) {
    device.reg(REG_TBL_GEN) = 5;
    device.reg(REG_TBL_OLDEST) = 4;
    device.raise(EVENT_TABLE);
    const std::vector<Access> expected = {
        writes(REG_EV_PENDING, 1U << EVENT_TABLE),
        reads(REG_TBL_OLDEST, 4),
        reads(REG_TBL_GEN, 5),
    };
    EXPECT_EQ(serve(EVENT_TABLE), expected);
}

TEST_F(Loop, MboxReadsTheSlot) {
    device.reg(REG_MB_STATE) = 0x00140001;
    device.raise(EVENT_MBOX);
    const std::vector<Access> expected = {
        writes(REG_EV_PENDING, 1U << EVENT_MBOX),
        reads(REG_MB_STATE, 0x00140001),
    };
    EXPECT_EQ(serve(EVENT_MBOX), expected);
}

TEST_F(Loop, LinkCopiesTheStateToTheHost) {
    for (const std::uint32_t link : {0U, 1U}) {
        const std::uint32_t number = 4 + link;
        device.reg(REG_LINK_STATE) = link;
        device.raise(EVENT_LINK);
        std::vector<Access> expected = {writes(REG_EV_PENDING, 1U << EVENT_LINK)};
        expected.append_range(record(number, EVENT_LINK));
        expected.push_back(reads(REG_LINK_STATE, link));
        expected.push_back(reads(REG_LINK_RATE, 10'000'000));
        expected.push_back(writes(REG_HOST_STATUS, link));
        EXPECT_EQ(serve(EVENT_LINK), expected);
    }
}

// DEV-05: a change right after the clear is served by this pass or by the next.
TEST_F(Loop, AChangeRightAfterTheClearIsNotLost) {
    device.raise(EVENT_LINK);
    device.after_access([this](const Access& access) {
        if (access == writes(REG_EV_PENDING, 1U << EVENT_LINK)) {
            device.after_access(nullptr);
            device.reg(REG_LINK_STATE) = 0;
            device.raise(EVENT_LINK);
        }
    });
    EXPECT_EQ(device.settle(), 2);
    EXPECT_EQ(device.reg(REG_HOST_STATUS), 0U);
}

// A pass at the time of the last sweep plus `age`, which is 0 at the CPU start.
class Watchdog : public testing::TestWithParam<std::uint32_t> {};

TEST_P(Watchdog, IsFedWhileTheLastSweepIsLessThan50MsOld) {
    const std::uint32_t start_time = GetParam();
    ScriptedDevice device;
    device.set_time(start_time);
    ASSERT_TRUE(device.start());
    device.settle();
    for (const bool handler : {false, true}) {
        for (const std::uint32_t age : {49'999U, 50'000U}) {
            device.set_time(start_time + age);
            if (handler) {
                device.raise(EVENT_MBOX);
            }
            device.take_accesses();
            EXPECT_EQ(device.pass(), handler);
            const bool fed = device.take_accesses().back() == writes(REG_WDOG_FEED, 1);
            EXPECT_EQ(fed, age == 49'999U) << age;
        }
    }
}

INSTANTIATE_TEST_SUITE_P(Loop, Watchdog, testing::Values(0U, 0xFFFFFF00U, 0xFFFF8000U));

}  // namespace
