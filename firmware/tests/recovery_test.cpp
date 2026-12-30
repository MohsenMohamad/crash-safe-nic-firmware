// Recovery of a queue whose DMA is stuck: docs/spec/firmware.md, "Queue reconciler", QRC-05.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "firmware/tests/commands.hpp"
#include "firmware/tests/queue_fixture.hpp"
#include "firmware/tests/scripted_device.hpp"
#include "interface/registers.h"

namespace {

constexpr std::uint32_t stuck = dma_deadline + 1;

class Recovery : public QueueTest {
  public:
    void set_age(std::uint32_t queue, std::uint32_t age) {
        device.queue_reg(queue, REG_Q_AGE_US) = age;
    }

    [[nodiscard]] static std::ptrdiff_t age_reads(const std::vector<Access>& accesses) {
        return std::ranges::count_if(accesses, [](const Access& access) {
            return access.address >= address_of(REG_QUEUE_BASE) &&
                   access.address < address_of(REG_QUEUE_BASE + (9 * REG_QUEUE_STRIDE)) &&
                   (access.address % REG_QUEUE_STRIDE) == REG_Q_AGE_US;
        });
    }
};

TEST_F(Recovery, StopsAQueueInTheSweepThatFindsItsDmaTooOld) {
    for (const std::uint32_t queue : {0U, 5U, control}) {
        for (const std::uint32_t state : {state::run, state::error}) {
            SCOPED_TRACE(testing::Message() << queue << " in " << state);
            device.set_time(0);
            ASSERT_TRUE(device.start());
            run_queues({queue});
            device.set_queue_state(queue, state);
            EXPECT_TRUE(settle().empty());
            // The largest age that is no fault.
            set_age(queue, dma_deadline);
            EXPECT_TRUE(queue_writes(serve(EVENT_TIMER, 10'000)).empty());
            EXPECT_EQ(state_of(queue), state);

            set_age(queue, stuck);
            // No other pass looks at the age.
            EXPECT_TRUE(queue_writes(serve(EVENT_HOST, 10'100)).empty());
            EXPECT_TRUE(queue_writes(serve(EVENT_QUEUE, 10'100)).empty());
            EXPECT_EQ(queue_writes(serve(EVENT_TIMER, 20'000)), writes_of(queue, {command::stop}));
            EXPECT_EQ(state_of(queue), state::stopping);
            device.queue_reg(queue, REG_Q_STATE) = state::disabled;
            device.queue_reg(queue, REG_Q_HOST) = 0;
        }
    }
}

// The sweep, then the call: nine levels, nine ages, nine STOP.
TEST_F(Recovery, StopsEveryStuckQueueInOnePass) {
    run_all();
    for (std::uint32_t queue = 0; queue < 9; queue++) {
        set_age(queue, 0xFFFFFFFF);
    }
    const std::vector<Access> accesses = serve(EVENT_TIMER, 10'000);
    std::vector<Access> expected;
    for (std::uint32_t queue = 0; queue < 9; queue++) {
        expected.append_range(writes_of(queue, {command::stop}));
    }
    EXPECT_EQ(queue_writes(accesses), expected);
    // 35 of a sweep, 9 ages, 3 of FEAT_DRIVER and LINK_RATE, 6 for each call.
    EXPECT_EQ(accesses.size(), 101U);
}

// An early sweep is a sweep.
TEST_F(Recovery, AnEarlySweepLooksAtTheAgeToo) {
    run_queues({4});
    set_age(4, stuck);
    device.reg(REG_ERR_STICKY) = 1;
    serve(EVENT_FATAL, 3'000);
    EXPECT_EQ(queue_writes(pass()), writes_of(4, {command::stop}));
}

TEST_F(Recovery, ReadsTheAgeInRunAndErrorOnly) {
    run_all();
    for (std::uint32_t queue = 0; queue < 9; queue++) {
        set_age(queue, stuck);
    }
    for (std::uint32_t queue = 0; queue <= 5; queue++) {
        device.queue_reg(queue, REG_Q_STATE) = queue;
    }
    for (std::uint32_t queue = 6; queue < 9; queue++) {
        device.queue_reg(queue, REG_Q_STATE) = state::halted;
    }
    const std::vector<Access> accesses = serve(EVENT_TIMER, 10'000);
    EXPECT_EQ(age_reads(accesses), 2);
    std::vector<Access> expected = writes_of(1, {command::stop});
    expected.append_range(writes_of(5, {command::stop}));
    EXPECT_EQ(queue_writes(accesses), expected);
}

// While a reset is requested the sweep reads no age. The HOST pass aborts the queue.
TEST_F(Recovery, DoesNotStartDuringAReset) {
    run_queues({4});
    set_age(4, stuck);
    device.reg(REG_HOST_STATE) = 1;  // The event is lost.
    const std::vector<Access> accesses = serve(EVENT_TIMER, 10'000);
    EXPECT_EQ(age_reads(accesses), 0);
    EXPECT_TRUE(queue_writes(accesses).empty());
    EXPECT_EQ(settle(), writes_of(4, {command::abort}));
}

// The whole way with DMA that never ends, and then the next one that does not end.
TEST_F(Recovery, ResumesTheQueueAndMayStartAgain) {
    run_queues({3});
    set_age(3, stuck);
    for (const std::uint32_t begin : {10'000U, 60'000U}) {
        SCOPED_TRACE(begin);
        EXPECT_EQ(queue_writes(serve(EVENT_TIMER, begin)), writes_of(3, {command::stop}));
        // The host wants the queue all the time.
        device.set_time(begin + 100);
        EXPECT_TRUE(settle().empty());
        EXPECT_EQ(queue_writes(serve(EVENT_TIMER, begin + 20'100)), writes_of(3, {command::abort}));
        device.set_time(begin + 20'200);
        EXPECT_TRUE(settle().empty());
        EXPECT_EQ(queue_writes(serve(EVENT_TIMER, begin + 40'200)),
                  writes_of(3, {command::force, command::resume}));
        EXPECT_EQ(state_of(3), state::run);
        EXPECT_TRUE(settle().empty());
        device.set_in_flight(3);
    }
    EXPECT_EQ(device.reg(REG_ERR_STICKY), 0U);
}

// The DMA ends after all, in STOPPING or in ABORTING.
TEST_F(Recovery, EndsWithTheFirstReadOfHalted) {
    for (const bool is_aborted : {false, true}) {
        for (const bool is_wanted : {true, false}) {
            SCOPED_TRACE(testing::Message() << is_aborted << is_wanted);
            device.set_time(0);
            ASSERT_TRUE(device.start());
            run_queues({3});
            set_age(3, stuck);
            serve(EVENT_TIMER, 10'000);
            set_age(3, 0);
            device.set_time(10'100);
            device.settle();
            if (is_aborted) {
                EXPECT_EQ(queue_writes(serve(EVENT_TIMER, 30'100)), writes_of(3, {command::abort}));
                device.settle();
            }
            device.queue_reg(3, REG_Q_HOST) = is_wanted ? 1 : 0;
            device.finish_dma(3);
            EXPECT_EQ(settle(),
                      is_wanted ? writes_of(3, {command::resume}) : std::vector<Access>{});
            // It is a normal queue again.
            device.enable_queue(3);
            settle();
            EXPECT_EQ(state_of(3), state::run);
        }
    }
}

// R13: a queue that is under recovery and still in RUN is wanted stopped in every pass.
TEST_F(Recovery, CountsAsWantedStopped) {
    run_queues({3});
    set_age(3, stuck);
    serve(EVENT_TIMER, 10'000);
    device.set_queue_state(3, state::error);  // What no device does. The flag shows.
    EXPECT_EQ(queue_writes(serve(EVENT_HOST, 10'100)), writes_of(3, {command::stop}));
}

// Each queue for itself: the end of one recovery neither waits for another nor ends it.
TEST_F(Recovery, OfOneQueueLeavesTheOthersAlone) {
    run_queues({3, 4, 5});
    set_age(3, stuck);
    serve(EVENT_TIMER, 10'000);
    set_age(4, stuck);
    serve(EVENT_TIMER, 20'000);
    device.set_time(20'100);
    device.settle();
    device.finish_dma(4);
    EXPECT_EQ(settle(), writes_of(4, {command::resume}));
    EXPECT_EQ(state_of(5), state::run);
    device.set_queue_state(3, state::error);  // As above.
    EXPECT_EQ(settle(), writes_of(3, {command::stop}));
}

// The next CPU start finds the age again, or the queue in one of the later states.
TEST_F(Recovery, GoesOnAfterACpuStart) {
    run_queues({3});
    set_age(3, stuck);
    device.set_time(3'000);
    ASSERT_TRUE(device.start());
    EXPECT_TRUE(settle().empty());
    EXPECT_EQ(queue_writes(serve(EVENT_TIMER, 13'000)), writes_of(3, {command::stop}));
    ASSERT_TRUE(device.start());
    EXPECT_TRUE(settle().empty());
    device.finish_dma(3);
    EXPECT_EQ(settle(), writes_of(3, {command::resume}));
}

// A reset in the middle. The driver after it gets its queue.
TEST_F(Recovery, EndsInAReset) {
    run_queues({3});
    set_age(3, stuck);
    serve(EVENT_TIMER, 10'000);
    device.request_reset();
    EXPECT_EQ(settle(), writes_of(3, {command::abort}));
    device.finish_dma(3);
    EXPECT_EQ(settle(), writes_of(3, {command::release}));
    EXPECT_EQ(device.resets(), 1);
    set_age(3, 0);
    device.set_driver_ok();
    EXPECT_EQ(settle(), writes_of(3, {command::start}));
}

// CCX-03 and CCX-05: ABORT of the control queue empties the slot under a command that waits.
// The next TABLE pass drops it. The queue fetches it again under a new number.
TEST_F(Recovery, OfTheControlQueueRunsTheCommandAgain) {
    for (const bool after_commit : {false, true}) {
        SCOPED_TRACE(after_commit);
        device.set_time(0);
        device.enable_queue(control, false);
        ASSERT_TRUE(device.start());
        run_queues({control});
        const std::size_t done = device.statuses().size();
        if (after_commit) {
            device.hold();
        } else {
            device.reg(REG_TBL_OLDEST) = device.reg(REG_TBL_GEN) - 1;
        }
        device.post(vlan_add(7));
        device.settle();
        visit(control, state::stopping, 1'000);
        EXPECT_EQ(queue_writes(serve(EVENT_TIMER, 21'000)), writes_of(control, {command::abort}));
        EXPECT_EQ(device.reg(REG_CC_STATE), 0U);
        device.settle();

        device.release();
        device.take_accesses();
        device.settle();
        for (const Access& access : device.take_accesses()) {
            EXPECT_NE(access.address, address_of(REG_TBL_CTL));
            EXPECT_NE(access.address, address_of(REG_CC_DONE));
        }
        EXPECT_EQ(device.statuses().size(), done);

        device.finish_dma(control);
        EXPECT_EQ(settle(), writes_of(control, {command::resume}));
        device.post(vlan_add(7));
        device.settle();
        EXPECT_EQ(device.statuses().size(), done + 1);
        EXPECT_EQ(device.reg(REG_ERR_STICKY), 0U);
    }
}

// The CPU stops after each access on the way from the sweep to RUN.
TEST(RestartInRecovery, AfterEachAccess) {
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
        device.set_in_flight(3);
        device.queue_reg(3, REG_Q_AGE_US) = stuck;
        device.after_access([&device](const Access& access) {
            if (access == writes_queue(3, REG_Q_CMD, command::stop)) {
                device.queue_reg(3, REG_Q_AGE_US) = 0;  // As if the next DMA were healthy.
            }
        });
        device.stop_after(accesses);
        goes_on = device.run_until(60'000);
        if (!goes_on) {
            ASSERT_TRUE(device.start(0x3C));
            ASSERT_TRUE(device.run_until(device.reg(REG_TIME_US) + 60'000));
        }
        for (std::uint32_t queue = 0; queue < 9; queue++) {
            ASSERT_EQ(device.queue_reg(queue, REG_Q_STATE), state::run) << queue;
        }
        ASSERT_EQ(device.reg(REG_ERR_STICKY), 0U);
        ASSERT_TRUE(device.faults().empty());
    }
    EXPECT_GT(accesses, 100U);
}

}  // namespace
