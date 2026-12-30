// The table of the reconciler and its deadlines: docs/spec/firmware.md, "Queue reconciler",
// QRC-01, QRC-03, QRC-04 and QRC-06.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <tuple>
#include <vector>

#include "firmware/tests/queue_fixture.hpp"
#include "firmware/tests/scripted_device.hpp"
#include "interface/registers.h"

namespace {

using QueueStop = QueueTest;

// What the host wants of the queue, one for each way to a column of the table.
enum class Wish : std::uint8_t { run, disabled, no_driver, reset };

std::uint32_t expected_command(std::uint32_t state, Wish wish) {
    const bool is_wanted = wish == Wish::run;
    const bool is_reset = wish == Wish::reset;
    switch (state) {
        case state::disabled:
            return is_wanted ? command::start : command::none;
        case state::run:
        case state::error:
            if (is_wanted) {
                return command::none;
            }
            return is_reset ? command::abort : command::stop;
        case state::stopping:
            return is_reset ? command::abort : command::none;
        case state::halted:
            if (is_wanted) {
                return command::resume;
            }
            return is_reset ? command::release : command::none;
        default:
            return command::none;
    }
}

std::uint32_t host_state(Wish wish) {
    switch (wish) {
        case Wish::reset:
            return 1;
        case Wish::no_driver:
            return 0;
        default:
            return 2;
    }
}

// Event, queue, state, wish.
using Cell = std::tuple<std::uint32_t, std::uint32_t, std::uint32_t, Wish>;
class QueueTable : public QueueTest, public testing::WithParamInterface<Cell> {};

// Every row and column without a deadline, in both passes that call for every queue.
TEST_P(QueueTable, GivesOneCommand) {
    const auto [event, queue, state, wish] = GetParam();
    device.set_in_flight(queue);
    device.queue_reg(queue, REG_Q_STATE) = state;
    device.queue_reg(queue, REG_Q_HOST) = wish == Wish::disabled ? 0 : 1;
    device.reg(REG_HOST_STATE) = host_state(wish);
    const std::vector<Access> accesses = serve(event, 25'000);

    const std::uint32_t code = expected_command(state, wish);
    if (code == command::none) {
        EXPECT_TRUE(queue_writes(accesses).empty());
    } else {
        EXPECT_EQ(queue_writes(accesses), writes_of(queue, {code}));
        // Recorded behind the records of the start and of HOST.
        const std::vector<Access> record =
            record_of(event == EVENT_HOST ? 5 : 4, 25'000, queue, code);
        EXPECT_FALSE(std::ranges::search(accesses, record).empty());
    }
    EXPECT_EQ(device.reg(REG_ERR_STICKY), 0U);
    EXPECT_TRUE(device.faults().empty());
}

INSTANTIATE_TEST_SUITE_P(Reconciler, QueueTable,
                         testing::Combine(testing::Values(EVENT_HOST, EVENT_QUEUE),
                                          testing::Values(0U, 3U, control), testing::Range(0U, 6U),
                                          testing::Values(Wish::run, Wish::disabled,
                                                          Wish::no_driver, Wish::reset)));

// A firmware of its own for each case of a loop.
class Case : public QueueTest {
    void TestBody() override {}
};

// The two states with a deadline: 20,000 µs from the first read, in each pass that calls, not
// one microsecond earlier, and also when the time wraps in between.
TEST(QueueDeadline, IsOverTwentyMillisecondsAfterTheFirstRead) {
    for (const std::uint32_t begin : {5'000U, 30'000U, 0xFFFFE000U, 0xFFFFB1E0U, 0x7FFFF000U}) {
        for (const std::uint32_t event : {EVENT_HOST, EVENT_QUEUE, EVENT_TIMER}) {
            for (const std::uint32_t queue : {5U, control}) {
                for (const std::uint32_t late : {0U, 1U, 700U}) {
                    SCOPED_TRACE(testing::Message() << begin << " event " << event << " queue "
                                                    << queue << " late " << late);
                    Case test;
                    test.device.set_time(begin - 3'000);
                    ASSERT_TRUE(test.device.start());
                    test.run_queues({queue});
                    const auto writes = [&](std::uint32_t time) {
                        return queue_writes(test.serve(event, time));
                    };
                    test.visit(queue, state::stopping, begin);
                    EXPECT_TRUE(writes(begin + 10'000).empty());
                    EXPECT_TRUE(writes(begin + dma_deadline - 1).empty());
                    EXPECT_EQ(writes(begin + dma_deadline + late),
                              writes_of(queue, {command::abort}));
                    EXPECT_EQ(test.state_of(queue), state::aborting);

                    // ABORTING has a deadline of its own, from its own first read.
                    const std::uint32_t second = begin + dma_deadline + 3'000;
                    test.device.set_time(second);
                    EXPECT_TRUE(test.settle().empty());
                    EXPECT_TRUE(writes(second + 10'000).empty());
                    EXPECT_TRUE(writes(second + dma_deadline - 1).empty());
                    EXPECT_EQ(writes(second + dma_deadline + late),
                              writes_of(queue, {command::force, command::resume}));
                    EXPECT_EQ(test.state_of(queue), state::run);
                    EXPECT_EQ(test.device.reg(REG_ERR_STICKY), 0U);
                }
            }
        }
    }
}

// The TIMER pass of a deadline without a sweep calls for this queue only, and every TIMER pass
// arms the earliest due time.
TEST_F(QueueStop, TheTimerIsArmedForTheEarliestDueTime) {
    run_all();
    visit(1, state::stopping, 4'000);
    visit(control, state::aborting, 7'000);
    EXPECT_EQ(device.reg(REG_TIMER_CMP), 10'000U);  // No other pass writes it.
    serve(EVENT_HOST, 9'000);
    EXPECT_EQ(device.reg(REG_TIMER_CMP), 10'000U);
    serve(EVENT_TIMER, 10'000);
    EXPECT_EQ(device.reg(REG_TIMER_CMP), 20'000U);
    serve(EVENT_TIMER, 20'000);
    EXPECT_EQ(device.reg(REG_TIMER_CMP), 24'000U);

    const std::uint32_t number = device.retained(0x0FFC);
    std::vector<Access> expected = {
        reads(REG_EV_PENDING, 1U << EVENT_TIMER),
        reads(REG_TIME_US, 24'000),
        writes(REG_EV_PENDING, 1U << EVENT_TIMER),
        reads(REG_HOST_STATE, 2),
        reads(REG_FEAT_DRIVER_LOW, 0x00CF0020),
        reads(REG_FEAT_DRIVER_HIGH, 0x10200001),
        reads(REG_LINK_RATE, 10'000'000),
        reads_queue(1, REG_Q_STATE, state::stopping),
        reads_queue(1, REG_Q_HOST, 1),
        writes_queue(1, REG_Q_CMD, command::abort),
    };
    expected.append_range(record_of(number, 24'000, 1, command::abort));
    expected.append_range(std::vector<Access>{
        writes(REG_TIMER_CMP, 27'000),
        writes(REG_TIMER_ON, 1),
        writes(REG_WDOG_FEED, 1),
    });
    EXPECT_EQ(serve(EVENT_TIMER, 24'000), expected);

    // FORCE, and the second call of QRC-06. The ABORTING of queue 1 is not read yet.
    expected[1] = reads(REG_TIME_US, 27'000);
    expected.resize(7);
    expected.append_range(std::vector<Access>{
        reads_queue(control, REG_Q_STATE, state::aborting),
        reads_queue(control, REG_Q_HOST, 1),
        writes_queue(control, REG_Q_CMD, command::force),
    });
    expected.append_range(record_of(number + 1, 27'000, control, command::force));
    expected.append_range(std::vector<Access>{
        reads_queue(control, REG_Q_STATE, state::halted),
        reads_queue(control, REG_Q_HOST, 1),
        writes_queue(control, REG_Q_CMD, command::resume),
    });
    expected.append_range(record_of(number + 2, 27'000, control, command::resume));
    expected.append_range(std::vector<Access>{
        writes(REG_TIMER_CMP, 30'000),
        writes(REG_TIMER_ON, 1),
        writes(REG_WDOG_FEED, 1),
    });
    device.reg(REG_EV_PENDING) = 0;
    device.reg(REG_QUEUE_PENDING) = 0;
    EXPECT_EQ(serve(EVENT_TIMER, 27'000), expected);
}

// The deadline lies before the wrap of the time, and the next sweep behind it.
TEST(QueueTimer, ComparesDueTimesAcrossTheWrap) {
    constexpr std::uint32_t begin = 0U - 25'000U;
    Case test;
    test.device.set_time(begin);
    ASSERT_TRUE(test.device.start());
    test.run_queues({1});
    test.visit(1, state::stopping, begin + 2'000);
    test.serve(EVENT_TIMER, begin + 10'000);
    test.serve(EVENT_TIMER, begin + 20'000);
    EXPECT_EQ(test.device.reg(REG_TIMER_CMP), 0U - 3'000U);
    EXPECT_EQ(queue_writes(test.serve(EVENT_TIMER, 0U - 3'000U)), writes_of(1, {command::abort}));
    EXPECT_EQ(test.device.reg(REG_TIMER_CMP), 5'000U);
}

// A sweep that is late by more than its period is due in the past, before every deadline.
TEST_F(QueueStop, AnOverdueSweepComesBeforeADeadline) {
    run_all();
    visit(1, state::stopping, 24'000);
    serve(EVENT_TIMER, 25'000);
    EXPECT_EQ(device.reg(REG_TIMER_CMP), 20'000U);
}

// R14: no command, and the deadline goes on.
TEST_F(QueueStop, SwitchingOffAndOnDoesNotTouchAStop) {
    run_all();
    visit(3, state::stopping, 5'000);
    device.set_time(12'000);
    device.enable_queue(3, false);
    EXPECT_TRUE(settle().empty());
    device.set_time(15'000);
    device.enable_queue(3);
    EXPECT_TRUE(settle().empty());
    EXPECT_TRUE(queue_writes(serve(EVENT_QUEUE, 24'999)).empty());
    EXPECT_EQ(queue_writes(serve(EVENT_QUEUE, 25'000)), writes_of(3, {command::abort}));
}

TEST_F(QueueStop, EveryVisitHasADeadlineOfItsOwn) {
    run_all();
    visit(3, state::stopping, 5'000);
    device.set_time(15'000);
    device.finish_dma(3);
    EXPECT_EQ(settle(), writes_of(3, {command::resume}));

    // The next stop. RUN has ended the first deadline.
    device.set_in_flight(3);
    device.set_time(16'000);
    device.enable_queue(3, false);
    EXPECT_EQ(settle(), writes_of(3, {command::stop}));
    EXPECT_TRUE(queue_writes(serve(EVENT_QUEUE, 25'000)).empty());
    EXPECT_TRUE(queue_writes(serve(EVENT_QUEUE, 35'999)).empty());
    EXPECT_EQ(queue_writes(serve(EVENT_QUEUE, 36'000)), writes_of(3, {command::abort}));
}

// Behind HALTED nothing is due but the sweep, and nothing is left of the visit.
TEST(QueueVisit, EndsWithHalted) {
    std::array<std::string, 2> states;
    for (const std::uint32_t early : {0U, 1U}) {
        Case test;
        test.run_queues({3});
        test.device.queue_reg(3, REG_Q_HOST) = 0;
        test.visit(3, state::stopping, 5'000 - early);
        test.device.set_time(6'000 - early);
        test.device.finish_dma(3);
        EXPECT_TRUE(test.settle().empty());
        test.serve(EVENT_TIMER, 10'000);
        test.serve(EVENT_TIMER, 20'000);
        EXPECT_EQ(test.serve(EVENT_TIMER, 25'000).size(), 6U);  // No sweep and no call.
        EXPECT_EQ(test.device.reg(REG_TIMER_CMP), 30'000U);
        states.at(early) = state_bytes();
    }
    EXPECT_EQ(states[0], states[1]);
}

TEST_F(QueueStop, AStopThatMeetsNoDmaIsOverAtOnce) {
    run_queues({3});
    device.finish_dma(3);
    device.enable_queue(3, false);
    EXPECT_EQ(settle(), writes_of(3, {command::stop}));
    EXPECT_EQ(state_of(3), state::halted);
    EXPECT_TRUE(queue_writes(serve(EVENT_HOST, 45'000)).empty());
    device.enable_queue(3);
    EXPECT_EQ(settle(), writes_of(3, {command::resume}));
}

// The next CPU start knows no deadline. The queue gets no command from it (SYS-03).
TEST_F(QueueStop, ACpuStartForgetsTheDeadline) {
    run_all();
    visit(3, state::stopping, 5'000);
    device.set_time(20'000);
    ASSERT_TRUE(device.start(0xFF));
    EXPECT_TRUE(settle().empty());
    EXPECT_TRUE(queue_writes(serve(EVENT_QUEUE, 25'000)).empty());
    EXPECT_TRUE(queue_writes(serve(EVENT_QUEUE, 39'999)).empty());
    EXPECT_EQ(queue_writes(serve(EVENT_QUEUE, 40'000)), writes_of(3, {command::abort}));
}

// Only a call of the reconciler starts a deadline. The sweep that finds a lost event does not.
TEST_F(QueueStop, TheReadOfASweepStartsNoDeadline) {
    run_all();
    device.queue_reg(3, REG_Q_STATE) = state::stopping;
    EXPECT_TRUE(queue_writes(serve(EVENT_TIMER, 10'000)).empty());
    device.set_time(10'050);
    EXPECT_TRUE(settle().empty());
    EXPECT_TRUE(queue_writes(serve(EVENT_QUEUE, 30'049)).empty());
    EXPECT_EQ(queue_writes(serve(EVENT_QUEUE, 30'050)), writes_of(3, {command::abort}));
}

// A HOST pass starts one, before the QUEUE pass of the same change.
TEST_F(QueueStop, TheReadOfAHostPassStartsADeadline) {
    run_all();
    device.set_queue_state(3, state::stopping);
    EXPECT_TRUE(queue_writes(serve(EVENT_HOST, 5'000)).empty());
    device.set_time(8'000);
    EXPECT_TRUE(settle().empty());
    EXPECT_EQ(queue_writes(serve(EVENT_QUEUE, 25'000)), writes_of(3, {command::abort}));
}

// R2 and R13: the DMA ends between the read and FORCE. It is refused, and the same pass goes on
// from HALTED.
TEST_F(QueueStop, ARefusedForceIsFollowedByTheSecondCall) {
    run_all();
    visit(3, state::aborting, 5'000);
    device.after_access([this](const Access& access) {
        if (access == reads_queue(3, REG_Q_HOST, 1)) {
            device.after_access(nullptr);
            device.finish_dma(3);
        }
    });
    EXPECT_EQ(queue_writes(serve(EVENT_HOST, 25'000)),
              writes_of(3, {command::force, command::resume}));
    EXPECT_EQ(device.reg(REG_ERR_STICKY), 1U);
    EXPECT_TRUE(settle().empty());
    EXPECT_EQ(device.reg(REG_ERR_STICKY), 0U);
}

// The same with ABORT. The next pass reads HALTED.
TEST_F(QueueStop, ARefusedAbortEndsTheVisitToo) {
    run_all();
    device.queue_reg(3, REG_Q_HOST) = 0;
    visit(3, state::stopping, 5'000);
    device.after_access([this](const Access& access) {
        if (access == reads_queue(3, REG_Q_HOST, 0)) {
            device.after_access(nullptr);
            device.finish_dma(3);
        }
    });
    EXPECT_EQ(queue_writes(serve(EVENT_HOST, 25'000)), writes_of(3, {command::abort}));
    EXPECT_EQ(device.reg(REG_ERR_STICKY), 1U);
    EXPECT_TRUE(settle().empty());
    EXPECT_EQ(state_of(3), state::halted);
    EXPECT_EQ(device.reg(REG_ERR_STICKY), 0U);
}

// R13: STOP is legal after RUN has become ERROR.
TEST_F(QueueStop, AStopThatMeetsAnErrorApplies) {
    run_all();
    device.enable_queue(3, false);
    device.after_access([this](const Access& access) {
        if (access == reads_queue(3, REG_Q_HOST, 0)) {
            device.after_access(nullptr);
            device.set_queue_state(3, state::error);
        }
    });
    EXPECT_EQ(settle(), writes_of(3, {command::stop}));
    EXPECT_EQ(state_of(3), state::stopping);
    EXPECT_EQ(device.reg(REG_ERR_STICKY), 0U);
}

// R13 for RESUME: refused, not repeated, and given again after the next enable.
TEST_F(QueueStop, AResumeThatMeetsADisableIsRefused) {
    run_all();
    device.finish_dma(3);
    device.set_queue_state(3, state::halted);
    device.after_access([this](const Access& access) {
        if (access == reads_queue(3, REG_Q_HOST, 1)) {
            device.after_access(nullptr);
            device.enable_queue(3, false);
        }
    });
    EXPECT_EQ(settle(), writes_of(3, {command::resume}));
    EXPECT_EQ(state_of(3), state::halted);
    EXPECT_EQ(device.reg(REG_ERR_STICKY), 0U);
    device.enable_queue(3);
    EXPECT_EQ(settle(), writes_of(3, {command::resume}));
    EXPECT_EQ(state_of(3), state::run);
}

// The last service of a queue is what its QUEUE pass read last, also behind FORCE. So the sweep
// finds nothing if the event of FORCE itself was lost, and finds the loss after a HOST pass.
TEST_F(QueueStop, TheSecondCallOfAQueuePassIsItsLastService) {
    for (const std::uint32_t event : {EVENT_QUEUE, EVENT_HOST}) {
        SCOPED_TRACE(event);
        device.set_time(0);
        ASSERT_TRUE(device.start());
        run_queues({2});
        device.queue_reg(2, REG_Q_HOST) = 0;
        visit(2, state::aborting, 5'000);
        EXPECT_EQ(queue_writes(serve(event, 25'000)), writes_of(2, {command::force}));
        device.reg(REG_EV_PENDING) = 0;
        device.reg(REG_QUEUE_PENDING) = 0;
        serve(EVENT_TIMER, 25'000);
        EXPECT_EQ(device.settle(), event == EVENT_QUEUE ? 0 : 1);
    }
}

// RESUME writes the rate of the present link (QRC-04).
TEST_F(QueueStop, AResumeTakesTheRateOfTheLink) {
    run_all();
    device.finish_dma(3);
    device.set_queue_state(3, state::halted);
    device.reg(REG_LINK_RATE) = 1'000'000;
    EXPECT_EQ(settle(), writes_of(3, {command::resume}, 976));
}

// QRC-03, for a stop at different distances from the next sweep. The time runs on by the longest
// legal pass each time.
TEST_F(QueueStop, ReachesHaltedWithinSixtyMillisecondsWithoutAnyDma) {
    for (const std::uint32_t begin : {100U, 4'950U, 9'950U, 0xFFFFC000U}) {
        SCOPED_TRACE(begin);
        device.set_time(begin - 50);
        ASSERT_TRUE(device.start());
        run_all();
        for (std::uint32_t queue = 0; queue < 9; queue++) {
            device.enable_queue(queue, false);
        }
        std::uint32_t last = 0;
        device.after_access([&](const Access& access) {
            if (access.kind == 'W' && access.value == command::force) {
                last = device.reg(REG_TIME_US);
            }
        });
        ASSERT_TRUE(device.run_until(begin + 80'000));
        device.after_access(nullptr);
        for (std::uint32_t queue = 0; queue < 9; queue++) {
            EXPECT_EQ(state_of(queue), state::halted);
        }
        EXPECT_GE(last - begin, 2 * dma_deadline);
        EXPECT_LE(last - begin, 60'000U);
        EXPECT_EQ(device.reg(REG_ERR_STICKY), 0U);
    }
}

}  // namespace
