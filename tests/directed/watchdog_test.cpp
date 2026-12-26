#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <vector>

#include "bench.hpp"
#include "host/checks/journal.hpp"
#include "host/checks/spec.hpp"
#include "interface/registers.h"

// W-LOP-03, W-LOP-07 and W-LOP-18: sweeps and feeding under load, without the timer, and
// when the timer fires in a pass.
namespace directed {
namespace {

class W_LOP_03 : public Row {};

/// One second. The start time is less than one µs after power-on.
void run_one_second(Bench& bench) {
    bench.suite().journal().keep_passes(false);
    bench.machine().run_until(1'000'000'000);
    const auto& journal = bench.journal();
    EXPECT_EQ(journal.starts().size(), 1U);
    EXPECT_GE(journal.sweeps(), 99U);
    EXPECT_LE(journal.sweeps(), 100U);
    EXPECT_EQ(journal.feeds(), journal.passes());
}

TEST_F(W_LOP_03, QueueAndMboxAllTheTime) {
    Bench bench;
    bench.clear_start();
    bench.raise(EVENT_QUEUE);
    bench.raise(EVENT_MBOX);
    bench.keep_pending({EVENT_QUEUE, EVENT_MBOX});
    run_one_second(bench);
    // No pass takes more than 25.6 us, so there are at least 39,062 in a second.
    trigger(bench.journal().passes() >= 39'062, "no wait in one second");
    // One of three events in turn: 12 runs, and 48 with a rotation every 16th.
    EXPECT_LE(bench.suite().waits().longest(EVENT_TIMER).runs,
              3 * nic::checks::spec::rotating_every());
    bench.finish();
}

TEST_F(W_LOP_03, NeighborIdle) {
    Bench bench;
    bench.clear_start();
    run_one_second(bench);
    trigger(bench.journal().passes() <= 1'200, "idle for one second");
    bench.finish();
}

class W_LOP_07 : public Row {};

TEST_F(W_LOP_07, ALostTimerEvent) {
    Bench bench;
    bench.clear_start();
    // The time between is long and full of passes.
    bench.suite().journal().keep_passes(false);
    const std::uint64_t start_ns = std::uint64_t{bench.start().sequence.time.value_or(0)} * 1'000;
    bench.machine().run_until(start_ns + 10'100'000);
    bench.machine().lose_next(EVENT_TIMER);
    bool enabled = true;
    bool toggle = true;
    bench.on_after = [&](const nic::Access& access) {
        if (toggle && clears(access, EVENT_QUEUE)) {
            enabled = !enabled;
            bench.machine().set_host_enable(0, enabled);
        }
    };
    bench.machine().set_host_enable(0, true);
    // In steps, to stop the host soon after the restart.
    std::uint64_t now_ns = start_ns + 10'100'000;
    while (bench.journal().starts().size() == 1 && now_ns < start_ns + 200'000'000) {
        now_ns += 1'000;
        bench.machine().run_until(now_ns);
    }
    toggle = false;
    const std::uint64_t lost_ns = bench.journal().last_loss_ns();
    trigger(bench.journal().losses() == 1 && lost_ns == start_ns + 20'000'000,
            "the TIMER event is lost at S + 20,000 us");

    ASSERT_EQ(bench.journal().starts().size(), 2U);
    EXPECT_EQ(bench.start(1).cause, 1U);
    const std::uint64_t restart_ns = bench.start(1).time_ns;
    EXPECT_GE(restart_ns, lost_ns + 139'948'800);
    EXPECT_LE(restart_ns, lost_ns + 140'051'200);
    // The watchdog had its last feed 100 ms before.
    const std::uint64_t sweeps = bench.journal().sweeps();
    bench.machine().run_until(restart_ns + 11'000'000);
    EXPECT_EQ(bench.journal().sweeps(), sweeps + 1);
    bench.finish();
}

TEST_F(W_LOP_07, NeighborNothingLost) {
    Bench bench;
    bench.clear_start();
    bench.suite().journal().keep_passes(false);
    bench.machine().run_until(10'100'000);
    bool enabled = true;
    bench.on_after = [&](const nic::Access& access) {
        if (clears(access, EVENT_QUEUE)) {
            enabled = !enabled;
            bench.machine().set_host_enable(0, enabled);
        }
    };
    bench.machine().set_host_enable(0, true);
    bench.machine().run_until(210'100'000);
    trigger(bench.journal().losses() == 0 && bench.journal().passes() >= 7'812,
            "no loss, and a change in every pass");
    EXPECT_EQ(bench.journal().starts().size(), 1U);
    bench.finish();
}

class W_LOP_18 : public Row {
  protected:
    /// Raises TIMER this long before the first sweep is due, and expects the sweeps at
    /// their times. Returns whether the timer fired in the TIMER pass before its clear.
    static bool raise_before_the_sweep(std::uint64_t before_ns) {
        bool cleared = false;
        bool fired = false;
        Bench bench;
        bench.clear_start();
        const std::uint64_t due_ns =
            (std::uint64_t{bench.start().sequence.time.value_or(0)} + 10'000) * 1'000;
        bench.machine().run_until(due_ns - before_ns);
        bench.on_before = [&](const nic::Access& access) {
            if (!cleared && clears(access, EVENT_TIMER)) {
                cleared = true;
                fired = !bench.suite().timeline().device.timer_armed();
            }
        };
        bench.raise(EVENT_TIMER);
        for (std::uint64_t sweep = 1; sweep <= 3; ++sweep) {
            const std::uint64_t sweep_ns = due_ns + ((sweep - 1) * 10'000'000);
            bench.machine().run_until(sweep_ns + 100'000);
            EXPECT_EQ(bench.journal().sweeps(), sweep) << before_ns << " ns before";
        }
        EXPECT_EQ(bench.journal().starts().size(), 1U);
        EXPECT_EQ(bench.run(9).event, EVENT_TIMER);
        bench.finish();
        return fired;
    }
};

/// The place of the TIME_US read is free, so the pass begins 1 to 16 accesses before.
TEST_F(W_LOP_18, TheTimerFiresBeforeTheClear) {
    int fired = 0;
    for (std::uint64_t accesses = 1; accesses <= 16; ++accesses) {
        fired += raise_before_the_sweep(accesses * 100) ? 1 : 0;
    }
    trigger(fired > 0, "the timer fires in a TIMER pass before its clear");
}

/// The timer is still armed when the pass ends.
TEST_F(W_LOP_18, NeighborLongBefore) {
    trigger(!raise_before_the_sweep(5'000'000), "a TIMER pass with nothing due");
}

}  // namespace
}  // namespace directed
