// The host reset with queues that are not DISABLED: docs/spec/firmware.md, "Host reset",
// HRS-01, HRS-02 and RST-05, and the longest passes of "Deadlines in numbers".

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <vector>

#include "firmware/tests/commands.hpp"
#include "firmware/tests/queue_fixture.hpp"
#include "firmware/tests/scripted_device.hpp"
#include "interface/registers.h"
#include "interface/settings.h"

namespace {

class QueueReset : public QueueTest {
  public:
    // Every queue in this state with a chain in flight, read by a QUEUE pass at `time`.
    void visit_all(std::uint32_t state, std::uint32_t time) {
        for (std::uint32_t queue = 0; queue < 9; queue++) {
            device.set_in_flight(queue);
            device.set_queue_state(queue, state);
        }
        device.set_time(time);
        EXPECT_TRUE(settle().empty());
    }
};

// The writes of the reset step and of CC_DONE.
std::vector<Access> steps(const std::vector<Access>& accesses) {
    std::vector<Access> steps;
    std::ranges::copy_if(accesses, std::back_inserter(steps), [](const Access& access) {
        return access.kind == 'W' && (access.address == address_of(REG_TBL_CTL) ||
                                      access.address == address_of(REG_RESET_DONE) ||
                                      access.address == address_of(REG_CC_DONE));
    });
    return steps;
}

// BEGIN, DEFAULTS, COMMIT, RESET_DONE.
std::vector<Access> whole_step() {
    return {writes(REG_TBL_CTL, 1), writes(REG_TBL_CTL, 3), writes(REG_TBL_CTL, 2),
            writes(REG_RESET_DONE, 1)};
}

// The row of the handoff with one queue in each state, up to RESET_DONE.
TEST_F(QueueReset, TakesEachStateToDisabled) {
    run_all();
    visit(2, state::stopping, 2'000);
    visit(3, state::aborting, 5'000);
    device.set_queue_state(4, state::halted);
    device.set_queue_state(5, state::error);
    device.queue_reg(6, REG_Q_STATE) = state::disabled;
    device.request_reset();
    std::vector<Access> expected;
    for (const std::uint32_t queue : {0U, 1U, 2U}) {
        expected.append_range(writes_of(queue, {command::abort}));
    }
    expected.append_range(writes_of(4, {command::release}));
    for (const std::uint32_t queue : {5U, 7U, 8U}) {
        expected.append_range(writes_of(queue, {command::abort}));
    }
    EXPECT_EQ(queue_writes(serve(EVENT_HOST, 9'000)), expected);
    // Every ABORTING is read now. No second ABORT.
    device.set_time(9'100);
    EXPECT_TRUE(settle().empty());

    // Queue 3 keeps the deadline that it had before the reset. The others follow.
    EXPECT_TRUE(queue_writes(serve(EVENT_HOST, 24'999)).empty());
    EXPECT_EQ(queue_writes(serve(EVENT_TIMER, 25'000)),
              writes_of(3, {command::force, command::release}));
    EXPECT_TRUE(settle().empty());
    EXPECT_EQ(device.resets(), 0);
    const std::vector<Access> last = serve(EVENT_TIMER, 29'100);
    EXPECT_EQ(queue_writes(last).size(), 12U);  // FORCE and RELEASE of six queues.
    EXPECT_EQ(steps(last), whole_step());
    EXPECT_EQ(device.resets(), 1);
    EXPECT_TRUE(settle().empty());
    EXPECT_EQ(device.reg(REG_ERR_STICKY), 0U);
}

// The numbers of the table, by event and by the state of all nine queues. The TIMER pass shares
// one read of HOST_STATE between the sweep and the calls, and needs one access less than 164.
TEST_F(QueueReset, OfNineQueuesFitsOnePass) {
    struct Row {
        std::uint32_t event;
        bool is_forced;
        std::size_t accesses;
    };
    for (const auto& [event, is_forced, accesses] :
         {Row{.event = EVENT_QUEUE, .is_forced = false, .accesses = 80},
          Row{.event = EVENT_HOST, .is_forced = false, .accesses = 82},
          Row{.event = EVENT_QUEUE, .is_forced = true, .accesses = 134},
          Row{.event = EVENT_HOST, .is_forced = true, .accesses = 136},
          Row{.event = EVENT_TIMER, .is_forced = true, .accesses = 163}}) {
        SCOPED_TRACE(testing::Message() << event << is_forced);
        device.set_time(0);
        ASSERT_TRUE(device.start());
        run_all();
        const int resets = device.resets();
        if (is_forced) {
            visit_all(state::aborting, 3'000);
        } else {
            for (std::uint32_t queue = 0; queue < 9; queue++) {
                device.queue_reg(queue, REG_Q_STATE) = state::halted;
            }
        }
        device.reg(REG_HOST_STATE) = 1;
        std::vector<Access> expected;
        for (std::uint32_t queue = 0; queue < 9; queue++) {
            expected.append_range(
                writes_of(queue, is_forced ? std::vector{command::force, command::release}
                                           : std::vector{command::release}));
        }
        const std::vector<Access> pass = serve(event, 23'000);
        EXPECT_EQ(queue_writes(pass), expected);
        EXPECT_EQ(steps(pass), whole_step());
        EXPECT_EQ(pass.size(), accesses);
        EXPECT_EQ(device.resets(), resets + 1);
        device.settle();
    }
}

// RST-05 with nine queues whose DMA never ends, at different distances from the next sweep and
// after every way into the reset.
TEST_F(QueueReset, OfNineStuckQueuesEndsWithinFortyMilliseconds) {
    for (const std::uint32_t begin : {100U, 4'950U, 9'950U, 0xFFFFC000U}) {
        for (const std::uint32_t state : {state::run, state::stopping, state::error}) {
            SCOPED_TRACE(testing::Message() << begin << " from " << state);
            device.set_time(begin - 50);
            ASSERT_TRUE(device.start());
            run_all();
            visit_all(state, begin);
            const int resets = device.resets();
            device.request_reset();
            std::uint32_t end = begin;
            device.after_access([&](const Access& access) {
                if (access == writes(REG_RESET_DONE, 1)) {
                    end = device.reg(REG_TIME_US);
                }
            });
            ASSERT_TRUE(device.run_until(begin + 60'000));
            device.after_access(nullptr);
            EXPECT_EQ(device.resets(), resets + 1);
            EXPECT_GE(end - begin, dma_deadline);
            EXPECT_LE(end - begin, 40'000U);
            EXPECT_EQ(device.reg(REG_ERR_STICKY), 0U);
        }
    }
}

// R11, the reset first: RESUME is refused, and the reset goes on.
TEST_F(QueueReset, AResumeThatMeetsAResetIsRefused) {
    run_queues({3});
    device.finish_dma(3);
    device.set_queue_state(3, state::halted);
    device.after_access([this](const Access& access) {
        if (access == reads_queue(3, REG_Q_HOST, 1)) {
            device.after_access(nullptr);
            device.request_reset();
        }
    });
    EXPECT_EQ(settle(), writes_of(3, {command::resume, command::release}));
    EXPECT_EQ(device.reg(REG_ERR_STICKY), 0U);
    EXPECT_EQ(device.resets(), 1);
}

// R10: the DMA ends between the read of STOPPING and ABORT. Refused, then RELEASE.
TEST_F(QueueReset, AnAbortThatMeetsHaltedIsRefused) {
    run_queues({3});
    visit(3, state::stopping, 1'000);
    device.request_reset();
    device.after_access([this](const Access& access) {
        if (access == reads_queue(3, REG_Q_HOST, 1)) {
            device.after_access(nullptr);
            device.finish_dma(3);
        }
    });
    EXPECT_EQ(settle(), writes_of(3, {command::abort, command::release}));
    EXPECT_EQ(device.reg(REG_ERR_STICKY), 0U);
    EXPECT_EQ(device.resets(), 1);
}

// R6 with a command that waits for an old generation: ABORT empties the slot, so the settings are
// the reset values and nothing is completed. Without the reset it completes.
TEST_F(QueueReset, DropsACommandThatWaits) {
    for (const bool after_commit : {false, true}) {
        for (const bool is_reset : {true, false}) {
            SCOPED_TRACE(testing::Message() << after_commit << is_reset);
            device.set_time(0);
            ASSERT_TRUE(device.start());
            run_queues({control});
            const std::size_t done = device.statuses().size();
            if (after_commit) {
                device.hold();
            } else {
                device.reg(REG_TBL_OLDEST) = device.reg(REG_TBL_GEN) - 1;
            }
            device.post(vq_pairs(3));
            device.settle();
            const std::uint32_t number = device.reg(REG_CC_SEQ);
            device.finish_dma(control);
            if (is_reset) {
                device.request_reset();
            }
            device.settle();
            EXPECT_EQ(device.statuses().size(), done);

            device.release();
            device.take_accesses();
            device.settle();
            std::vector<Access> expected;
            if (is_reset) {
                expected = whole_step();
            } else {
                if (!after_commit) {
                    expected = {writes(REG_TBL_CTL, 1), writes(REG_TBL_CTL, 2)};
                }
                expected.push_back(writes(REG_CC_DONE, number & 0xFFFFU));
            }
            EXPECT_EQ(steps(device.take_accesses()), expected);
            EXPECT_EQ(device.statuses().size(), done + (is_reset ? 0 : 1));
            EXPECT_EQ(device.settings().at(SET_PAIRS), is_reset ? 1U : 3U);
            EXPECT_EQ(device.reg(REG_ERR_STICKY), 0U);
            if (!is_reset) {
                device.request_reset();
                device.settle();
            }
        }
    }
}

// Up to the bound of RST-05, and then behind the end of the last packet. Returns false if the CPU
// stopped.
bool finish(ScriptedDevice& device) {
    if (!device.run_until(device.reg(REG_TIME_US) + 40'000)) {
        return false;
    }
    device.release();
    return device.run_until(device.reg(REG_TIME_US) + 1'000);
}

// HRS-02: the CPU stops after each access between the request and RESET_DONE, with DMA that never
// ends and an old generation in the way.
TEST(RestartInQueueReset, AfterEachAccess) {
    std::size_t accesses = 1;
    for (bool goes_on = false; !goes_on; accesses++) {
        SCOPED_TRACE(accesses);
        ScriptedDevice device;
        device.negotiate(offered);
        ASSERT_TRUE(device.start());
        for (std::uint32_t queue = 0; queue < 9; queue++) {
            device.queue_reg(queue, REG_Q_HOST) = 1;
        }
        device.set_driver_ok();
        device.settle();
        device.set_in_flight(1);
        device.set_in_flight(control);
        device.post(vq_pairs(3));
        device.hold();
        device.request_reset();
        device.stop_after(accesses);
        goes_on = finish(device);
        if (!goes_on) {
            ASSERT_TRUE(device.resets() == 0 || device.settings().at(SET_PAIRS) == 1);
            ASSERT_TRUE(device.start(0x3C));
            ASSERT_TRUE(finish(device));
        }
        ASSERT_EQ(device.resets(), 1);
        ASSERT_EQ(device.settings().at(SET_PAIRS), 1U);
        ASSERT_EQ(device.reg(REG_HOST_STATE), 0U);
        ASSERT_EQ(device.reg(REG_ERR_STICKY), 0U);
        ASSERT_FALSE(device.is_transaction_open());
        for (std::uint32_t queue = 0; queue < 9; queue++) {
            ASSERT_EQ(device.queue_reg(queue, REG_Q_STATE), state::disabled) << queue;
        }
    }
    EXPECT_GT(accesses, 163U);
}

}  // namespace
