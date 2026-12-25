#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <vector>

#include "bench.hpp"
#include "host/checks/journal.hpp"
#include "interface/registers.h"

// W-LOP-03 and W-LOP-07: sweeps and feeding under load and without the timer.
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
    EXPECT_LE(bench.suite().waits().longest(EVENT_TIMER).runs, 48U);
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

}  // namespace
}  // namespace directed
