// The sweep and its timer: LOP-05 and docs/spec/firmware.md, "Sweep".

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <ostream>
#include <string>
#include <vector>

#include "firmware/tests/commands.hpp"
#include "firmware/tests/scripted_device.hpp"
#include "interface/registers.h"

namespace {

constexpr std::uint32_t period = 10'000;

class Sweep : public testing::Test {
  public:
    Sweep() { begin(0); }

    // An idle firmware behind a complete start at this time.
    void begin(std::uint32_t time) {
        device.after_access(nullptr);
        device.set_time(time);
        EXPECT_TRUE(device.start());
        EXPECT_EQ(device.settle(), 8);
        device.take_accesses();
    }

    // A TIMER pass at this time. Returns whether it swept.
    bool timer_pass(std::uint32_t time) {
        device.set_time(time);
        device.raise(EVENT_TIMER);
        device.take_accesses();
        EXPECT_EQ(device.pass(), true);
        const std::vector<Access> accesses = device.take_accesses();
        // Whatever else happened, the timer is armed at the end.
        EXPECT_EQ(accesses.at(accesses.size() - 3).address, address_of(REG_TIMER_CMP));
        EXPECT_EQ(accesses.at(accesses.size() - 2), writes(REG_TIMER_ON, 1));
        return accesses.size() > 6;
    }

    [[nodiscard]] std::uint32_t armed_for() { return device.reg(REG_TIMER_CMP); }

    ScriptedDevice device;
};

TEST_F(Sweep, ReadsEveryLevelBeforeThePendingBits) {
    device.set_time(period);
    device.raise(EVENT_TIMER);
    EXPECT_EQ(device.pass(), true);
    std::vector<Access> expected = {
        reads(REG_EV_PENDING, 1U << EVENT_TIMER),
        reads(REG_TIME_US, period),
        writes(REG_EV_PENDING, 1U << EVENT_TIMER),
        reads(REG_HOST_STATE, 0),
        reads(REG_ERR_STICKY, 0),
        reads(REG_LINK_STATE, 1),
        reads(REG_LINK_RATE, 10'000'000),
        reads(REG_CC_STATE, 0),
        reads(REG_CC_SEQ, 0),
        reads(REG_TBL_OLDEST, 0),
        reads(REG_TBL_GEN, 0),
        reads(REG_MB_STATE, 0),
    };
    for (std::uint32_t queue = 0; queue < 9; queue++) {
        expected.push_back(reads_queue(queue, REG_Q_STATE, 0));
        expected.push_back(reads_queue(queue, REG_Q_HOST, 0));
    }
    expected.append_range(std::vector<Access>{
        reads(REG_EV_PENDING, 0),
        reads(REG_QUEUE_PENDING, 0),
        writes(REG_TIMER_CMP, 2 * period),
        writes(REG_TIMER_ON, 1),
        writes(REG_WDOG_FEED, 1),
    });
    EXPECT_EQ(device.take_accesses(), expected);
    EXPECT_EQ(device.pass(), false);
}

TEST_F(Sweep, KeepsItsScheduleAcrossTheWrapOfTheTime) {
    for (const std::uint32_t start : {0U, 0xFFFFD000U, 0xFFFFF000U}) {
        begin(start);
        EXPECT_EQ(armed_for(), start + period);
        EXPECT_FALSE(timer_pass(start + period - 1));  // Not due, and armed again.
        EXPECT_EQ(armed_for(), start + period);
        EXPECT_TRUE(timer_pass(start + period + 700));  // Late. The next one is not.
        EXPECT_EQ(armed_for(), start + (2 * period));
        EXPECT_TRUE(timer_pass(start + (2 * period)));
        EXPECT_EQ(armed_for(), start + (3 * period));
    }
}

TEST_F(Sweep, AnEarlySweepDoesNotMoveTheSchedule) {
    device.set_time(4'000);
    device.reg(REG_ERR_STICKY) = 1;
    device.raise(EVENT_FATAL);
    EXPECT_EQ(device.pass(), true);
    EXPECT_TRUE(timer_pass(4'001));
    EXPECT_EQ(armed_for(), period);
    EXPECT_FALSE(timer_pass(4'002));  // The request is used up.
    EXPECT_TRUE(timer_pass(period));
    EXPECT_EQ(armed_for(), 2 * period);
}

// One level that changes without its pending bit, and the pass that must follow.
struct Loss {
    std::string name;
    std::uint32_t event;
    std::function<void(ScriptedDevice&)> change;
};

void PrintTo(const Loss& loss, std::ostream* out) { *out << loss.name; }

class LostEvent : public Sweep, public testing::WithParamInterface<Loss> {
  public:
    // The first clear after the accesses taken so far, as the event it serves.
    std::uint32_t next_served() {
        EXPECT_EQ(device.pass(), true);
        for (const Access& access : device.take_accesses()) {
            if (access.kind == 'W' && access.address == address_of(REG_QUEUE_PENDING)) {
                return EVENT_QUEUE;
            }
            if (access.kind == 'W' && access.address == address_of(REG_EV_PENDING)) {
                return static_cast<std::uint32_t>(__builtin_ctz(access.value));
            }
        }
        return EVENT_COUNT;
    }
};

TEST_P(LostEvent, IsServedAfterTheNextSweepAndOnlyOnce) {
    GetParam().change(device);
    EXPECT_EQ(device.pass(), false);
    EXPECT_TRUE(timer_pass(period));
    EXPECT_EQ(next_served(), GetParam().event);
    device.settle();
    // FATAL asks for an early sweep, which finds nothing either.
    EXPECT_TRUE(timer_pass(2 * period));
    EXPECT_EQ(device.pass(), false);
}

TEST_P(LostEvent, IsNotLostIfItsPendingBitIsSetWhenTheSweepReadsIt) {
    GetParam().change(device);
    // The bit appears after the last level was read.
    device.after_access([this](const Access& access) {
        if (access == reads_queue(8, REG_Q_HOST, 0)) {
            device.after_access(nullptr);
            device.reg(REG_QUEUE_PENDING) = GetParam().event == EVENT_QUEUE ? 0x101 : 0;
            device.raise(GetParam().event);
        }
    });
    EXPECT_TRUE(timer_pass(period));
    // Without the hardware bits, only a software-pending bit could cause a pass.
    device.reg(REG_EV_PENDING) = 0;
    device.reg(REG_QUEUE_PENDING) = 0;
    EXPECT_EQ(device.pass(), false);
}

INSTANTIATE_TEST_SUITE_P(
    Sweep, LostEvent,
    testing::Values(
        Loss{.name = "ErrSticky",
             .event = EVENT_FATAL,
             .change = [](ScriptedDevice& device) { device.reg(REG_ERR_STICKY) = 2; }},
        Loss{.name = "HostState",
             .event = EVENT_HOST,
             .change = [](ScriptedDevice& device) { device.reg(REG_HOST_STATE) = 1; }},
        Loss{.name = "QueueState",
             .event = EVENT_QUEUE,
             .change = [](ScriptedDevice& device) { device.queue_reg(8, REG_Q_STATE) = 1; }},
        Loss{.name = "QueueHost",
             .event = EVENT_QUEUE,
             .change = [](ScriptedDevice& device) { device.queue_reg(0, REG_Q_HOST) = 1; }},
        Loss{.name = "CommandState",
             .event = EVENT_CTRL,
             .change = [](ScriptedDevice& device) { device.reg(REG_CC_STATE) = 0x00020001; }},
        Loss{.name = "CommandNumber",
             .event = EVENT_CTRL,
             .change = [](ScriptedDevice& device) { device.reg(REG_CC_SEQ) = 1; }},
        Loss{.name = "Generation",
             .event = EVENT_TABLE,
             .change = [](ScriptedDevice& device) { device.reg(REG_TBL_GEN) = 1; }},
        Loss{.name = "MailboxState",
             .event = EVENT_MBOX,
             .change = [](ScriptedDevice& device) { device.reg(REG_MB_STATE) = 1; }},
        Loss{.name = "LinkState",
             .event = EVENT_LINK,
             .change = [](ScriptedDevice& device) { device.reg(REG_LINK_STATE) = 0; }},
        Loss{.name = "LinkRate",
             .event = EVENT_LINK,
             .change = [](ScriptedDevice& device) { device.reg(REG_LINK_RATE) = 5; }}),
    [](const testing::TestParamInfo<Loss>& loss) { return loss.param.name; });

TEST_F(Sweep, APendingQueueDoesNotHideTheLossOfAnother) {
    // Queue 2 is pending as the sweep reads the pending bits. Queue 5 was lost.
    device.queue_reg(5, REG_Q_HOST) = 1;
    device.after_access([this](const Access& access) {
        if (access.address == address_of(REG_MB_STATE)) {
            device.raise_queue(2);
        }
    });
    EXPECT_TRUE(timer_pass(period));
    device.after_access(nullptr);
    EXPECT_EQ(device.pass(), true);
    // Step 2 of the loop: the software-pending bit was set, so every queue.
    const std::vector<Access> accesses = device.take_accesses();
    EXPECT_NE(std::ranges::find(accesses, writes(REG_QUEUE_PENDING, 0x1FF)), accesses.end());
    EXPECT_NE(std::ranges::find(accesses, reads_queue(5, REG_Q_HOST, 1)), accesses.end());
}

TEST_F(Sweep, FindsALossThatFollowsItsReadInTheNextSweep) {
    device.after_access([this](const Access& access) {
        // The sweep has read HOST_STATE. It changes now, and its event is lost.
        if (access.address == address_of(REG_HOST_STATE)) {
            device.after_access(nullptr);
            device.reg(REG_HOST_STATE) = 2;
        }
    });
    EXPECT_TRUE(timer_pass(period));
    EXPECT_EQ(device.pass(), false);
    EXPECT_TRUE(timer_pass(2 * period));
    EXPECT_EQ(device.pass(), true);
    EXPECT_EQ(device.take_accesses().at(2), writes(REG_EV_PENDING, 1U << EVENT_HOST));
}

// The levels of CTRL and TABLE around a command, docs/spec/firmware.md, "Sweep".
class SweepAndCommand : public Sweep {
  public:
    SweepAndCommand() { device.reg(REG_FEAT_DRIVER_LOW) = static_cast<std::uint32_t>(offered); }

    // Serves this event without a trace of it: the bit is not set again.
    void lose(std::uint32_t event) { device.reg(REG_EV_PENDING) &= ~(1U << event); }
};

TEST_F(SweepAndCommand, ExpectsAnEmptySlotAfterCcDone) {
    device.post(vlan_add(7));
    EXPECT_EQ(device.pass(), true);
    EXPECT_EQ(device.statuses().size(), 1U);
    lose(EVENT_CTRL);  // The slot is empty, which the firmware knows.
    EXPECT_TRUE(timer_pass(period));
    EXPECT_EQ(device.pass(), false);
}

TEST_F(SweepAndCommand, FindsACommandWhoseEventWasLost) {
    device.post(vlan_add(7));
    EXPECT_EQ(device.pass(), true);
    device.post(vlan_add(8));
    lose(EVENT_CTRL);
    EXPECT_TRUE(timer_pass(period));
    EXPECT_EQ(device.pass(), true);
    EXPECT_EQ(device.statuses().size(), 2U);
}

// Whatever the last service of TABLE read, the waiting command goes on.
TEST_F(SweepAndCommand, FindsTheLostEndOfAWait) {
    std::uint32_t time = 0;
    for (const bool after_commit : {false, true}) {
        for (const bool table_served : {false, true}) {
            SCOPED_TRACE(testing::Message() << after_commit << table_served);
            const std::size_t done = device.statuses().size();
            if (after_commit) {
                device.hold();
            } else {
                device.reg(REG_TBL_OLDEST) = device.reg(REG_TBL_GEN) - 1;
            }
            device.post(vlan_add(7));
            EXPECT_EQ(device.pass(), true);
            lose(EVENT_TABLE);
            if (table_served) {
                device.raise(EVENT_TABLE);
                EXPECT_EQ(device.pass(), true);
            }
            // As long as the command has to wait, nothing is lost.
            time += period;
            EXPECT_TRUE(timer_pass(time));
            EXPECT_EQ(device.pass(), false);
            EXPECT_EQ(device.statuses().size(), done);

            device.release();
            lose(EVENT_TABLE);
            time += period;
            EXPECT_TRUE(timer_pass(time));
            EXPECT_EQ(device.pass(), true);
            EXPECT_EQ(device.statuses().size(), done + 1);
            device.settle();
        }
    }
}

// The TABLE pass that drops a command reads the slot, but does not serve CTRL.
TEST_F(SweepAndCommand, FindsALostCommandBehindADroppedOne) {
    device.hold();
    device.post(vlan_add(7));
    EXPECT_EQ(device.pass(), true);
    device.reg(REG_CC_STATE) = 0;
    device.post(vlan_add(8));
    lose(EVENT_CTRL);
    device.release();
    EXPECT_EQ(device.pass(), true);
    EXPECT_EQ(device.pass(), false);
    EXPECT_TRUE(device.statuses().empty());
    EXPECT_TRUE(timer_pass(period));
    EXPECT_EQ(device.pass(), true);
    EXPECT_EQ(device.statuses().size(), 1U);
}

// A command waits until a pass drops it, also when ABORT has emptied its slot. The CTRL pass that
// finds the slot empty drops nothing. The TABLE pass does, without a write.
TEST_F(SweepAndCommand, ACommandWithoutItsSlotStillWaits) {
    for (const bool after_commit : {false, true}) {
        for (const bool table_served : {false, true}) {
            SCOPED_TRACE(testing::Message() << after_commit << table_served);
            begin(0);
            if (after_commit) {
                device.hold();
            } else {
                device.reg(REG_TBL_OLDEST) = device.reg(REG_TBL_GEN) - 1;
            }
            device.post(vlan_add(7));
            device.settle();
            lose(EVENT_TABLE);
            if (table_served) {
                device.raise(EVENT_TABLE);
                device.settle();
            }
            device.reg(REG_CC_STATE) = 0;
            device.raise(EVENT_CTRL);
            EXPECT_EQ(device.settle(), 1);
            EXPECT_TRUE(timer_pass(period));
            EXPECT_EQ(device.pass(), false);

            device.release();
            lose(EVENT_TABLE);
            EXPECT_TRUE(timer_pass(2 * period));
            // EV_PENDING, TIME_US, the clear, the generations, the slot, WDOG_FEED.
            device.take_accesses();
            EXPECT_EQ(device.pass(), true);
            const std::vector<Access> accesses = device.take_accesses();
            EXPECT_EQ(accesses.size(), 8U);
            EXPECT_EQ(accesses.at(2), writes(REG_EV_PENDING, 1U << EVENT_TABLE));
            EXPECT_TRUE(device.statuses().empty());

            // Dropped. The next loss is judged by the last service again.
            EXPECT_TRUE(timer_pass(3 * period));
            EXPECT_EQ(device.pass(), false);
        }
    }
}

// The next command drops the one before it and is refused, so nothing waits. The sweep compares
// with the last TABLE pass only, whatever the CTRL pass or an earlier sweep read.
TEST_F(SweepAndCommand, ARefusedCommandEndsTheWaitOfTheOneBefore) {
    for (const bool is_served_settled : {false, true}) {
        for (const bool is_settled : {false, true}) {
            SCOPED_TRACE(testing::Message() << is_served_settled << is_settled);
            device.reg(REG_TBL_OLDEST) = device.reg(REG_TBL_GEN);
            begin(0);  // Its TABLE pass reads two equal generations.
            device.reg(REG_TBL_OLDEST) = device.reg(REG_TBL_GEN) - 1;
            device.post(vlan_add(7));
            device.settle();
            if (!is_served_settled) {
                device.raise(EVENT_TABLE);
                device.settle();
            }
            const std::size_t done = device.statuses().size();
            device.reg(REG_CC_STATE) = 0;
            device.post(vlan_add(4096));
            device.settle();
            EXPECT_EQ(device.statuses().size(), done + 1);
            if (is_settled) {
                device.release();
                lose(EVENT_TABLE);
            }
            EXPECT_TRUE(timer_pass(period));
            EXPECT_EQ(device.settle(), is_settled == is_served_settled ? 0 : 1);
            EXPECT_TRUE(timer_pass(2 * period));
            EXPECT_EQ(device.settle(), 0);
        }
    }
}

// The last service of TABLE is what a TABLE pass read last, also in step 5. A CTRL pass
// reads the same registers and serves nothing of TABLE.
TEST_F(SweepAndCommand, ComparesWithTheLastTablePassWhenNothingWaits) {
    for (const bool commits_in_table_pass : {false, true}) {
        begin(0);
        device.reg(REG_TBL_OLDEST) = device.reg(REG_TBL_GEN) - (commits_in_table_pass ? 1 : 0);
        device.hold();
        device.post(vlan_add(7));
        EXPECT_EQ(device.pass(), true);
        if (commits_in_table_pass) {
            device.reg(REG_TBL_OLDEST) = device.reg(REG_TBL_GEN);
            device.raise(EVENT_TABLE);
            EXPECT_EQ(device.pass(), true);
        }
        ASSERT_NE(device.reg(REG_TBL_OLDEST), device.reg(REG_TBL_GEN));
        // The next command is refused, so nothing waits any more.
        device.reg(REG_CC_STATE) = 0;
        device.post(vlan_add(4096));
        lose(EVENT_TABLE);
        EXPECT_EQ(device.pass(), true);
        lose(EVENT_CTRL);
        EXPECT_TRUE(timer_pass(period));
        EXPECT_EQ(device.pass(), !commits_in_table_pass);
        device.release();
        device.settle();
    }
}

TEST(SmallProfile, TouchesItsFiveQueuesOnly) {
    ScriptedDevice device(ScriptedDevice::small);
    std::uint32_t last = 0;
    device.after_access([&last](const Access& access) {
        if (access.address >= address_of(REG_QUEUE_BASE) && access.address < RETAINED_BASE) {
            last = std::max(last, access.address);
        }
    });
    ASSERT_TRUE(device.start());
    device.settle();
    device.set_time(period);
    device.raise(EVENT_TIMER);
    EXPECT_EQ(device.settle(), 1);
    EXPECT_EQ(last, address_of(0x200 + (4 * 0x40) + REG_Q_HOST));
}

}  // namespace
