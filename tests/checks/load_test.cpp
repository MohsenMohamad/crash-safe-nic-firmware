#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "generator.hpp"
#include "host/checks/check.hpp"
#include "host/checks/spec.hpp"
#include "host/checks/suite.hpp"
#include "interface/registers.h"
#include "script.hpp"

// The saturating load of the gate, and the counters that the rows read from a record.
namespace {

namespace spec = nic::checks::spec;
using nic::checks::Suite;
using script::Generator;
using script::Script;
using script::Style;

void feed_to(Suite& suite, const Script& record) {
    for (const auto& entry : record.entries()) {
        suite.observe(entry);
    }
    suite.finish(script::tally_of(record.entries()));
}

/// 100 ms with every event raised again right after its clear, then the drain.
Generator saturated(const Style& style) {
    Generator g{style};
    g.start(0);
    g.after_clear = [&g](std::uint32_t event) {
        event == EVENT_QUEUE ? g.raise_queue(0) : g.raise(event);
    };
    const std::uint64_t end_ns = g.record().now_ns() + 100'000'000;
    while (g.record().now_ns() < end_ns) {
        g.pass();
    }
    g.after_clear = nullptr;
    g.settle();
    g.record().close();
    return g;
}

TEST(SaturatingLoad, TheLongestWaits) {
    // Seed 0 is the plainest style. The others choose the freedoms.
    for (const std::uint64_t seed : {0U, 1U, 7U, 20U}) {
        const Style style = seed == 0 ? Style{} : script::style_of(seed);
        SCOPED_TRACE(describe(style));
        const Generator g = saturated(style);
        Suite suite{nic::Profile::primary, {}};
        suite.journal().keep_passes(false);
        feed_to(suite, Generator{g}.record());
        EXPECT_EQ(suite.report(), "");
        for (std::uint32_t event = 0; event < EVENT_COUNT; ++event) {
            const auto& longest = suite.waits().longest(event);
            EXPECT_EQ(longest.runs, event == EVENT_FATAL ? 2U : 32U) << event;
            EXPECT_LE(longest.ns, 850'000U) << event;
            EXPECT_GT(longest.count, 100U) << event;
        }
        EXPECT_EQ(suite.waits().open_runs(suite.timeline().cpu), 0U);
        EXPECT_EQ(suite.journal().starts().size(), 1U);
    }
}

/// CTRL is set in run 9. Runs 10 to 15 serve HOST, run 12 by rotation, and run 16 rotates to
/// CTRL. That is longer than its four runs after the start.
TEST(WaitMeter, CountsRunsBehindThePassOfTheEvent) {
    Generator g;
    g.clear_start();
    int again = 0;
    g.raise(EVENT_HOST);
    g.after_clear = [&](std::uint32_t event) {
        if (event != EVENT_HOST) {
            return;
        }
        if (++again == 1) {
            g.raise(EVENT_CTRL);
        }
        if (again <= 9) {
            g.raise(EVENT_HOST);
        }
    };
    g.settle();
    g.record().close();
    Suite suite{nic::Profile::primary, {}};
    feed_to(suite, g.record());
    EXPECT_EQ(suite.report(), "");
    const auto starts = suite.journal().starts();
    EXPECT_EQ(starts[0].events(15, 16), (std::vector<std::uint32_t>{EVENT_HOST, EVENT_CTRL}));
    EXPECT_EQ(suite.waits().longest(EVENT_CTRL).runs, 7U);
    EXPECT_EQ(suite.waits().longest(EVENT_CTRL).count, 2U);
    // From clear to clear: seven HOST passes with 8 accesses each.
    EXPECT_EQ(suite.waits().longest(EVENT_CTRL).ns, 5'600U);
}

/// While an event waits, the meter says for how long.
TEST(WaitMeter, AnOpenWait) {
    Generator g;
    g.start(0);
    g.after_clear = [&g](std::uint32_t) { g.raise(EVENT_FATAL); };
    for (int i = 0; i < 12; ++i) {
        g.pass();
    }
    Suite suite{nic::Profile::primary, {}};
    for (const auto& entry : g.record().entries()) {
        suite.observe(entry);
    }
    EXPECT_EQ(suite.waits().open_runs(suite.timeline().cpu), 12U);
}

TEST(Journal, KeepsWhatHappened) {
    Generator g;
    g.clear_start();
    g.run_until(10'100'000);
    g.lose_next(EVENT_QUEUE);
    g.enable(8, true);
    g.run_until(22'000'000);
    g.start(1);
    g.settle();
    g.record().close();
    Suite suite{nic::Profile::primary, {}};
    feed_to(suite, g.record());
    ASSERT_EQ(suite.report(), "");

    const auto& journal = suite.journal();
    ASSERT_EQ(journal.starts().size(), 2U);
    const auto& first = journal.starts()[0];
    EXPECT_EQ(first.cause, 0U);
    EXPECT_EQ(journal.starts()[1].cause, 1U);
    EXPECT_EQ(journal.starts()[1].time_ns, 22'000'000U);
    EXPECT_EQ(first.sequence.time, 0U);
    EXPECT_EQ(first.sequence.written(spec::reg(REG_FW_STATE)), std::vector<std::uint32_t>{1});
    EXPECT_EQ(first.events(1, 8), (std::vector<std::uint32_t>{0, 1, 2, 3, 4, 5, 6, 7}));
    // Run 9 and 10 sweep, and run 11 serves the lost event.
    EXPECT_EQ(first.events(9, 100),
              (std::vector<std::uint32_t>{EVENT_TIMER, EVENT_TIMER, EVENT_QUEUE}));
    EXPECT_TRUE(first.run(10)->swept);
    EXPECT_FALSE(first.run(6)->swept);
    EXPECT_EQ(first.run(11)->queues, 0x1FFU);
    EXPECT_EQ(first.run(11)->pending, 0U);
    EXPECT_EQ(first.run(11)->read(spec::queue_reg(8, REG_Q_HOST)), 1U);
    EXPECT_EQ(first.run(12), nullptr);
    EXPECT_EQ(journal.sweeps(), 2U);
    EXPECT_EQ(journal.losses(), 1U);
    EXPECT_EQ(journal.last_loss_ns(), 10'100'000U);
    // 19 runs and an idle pass behind runs 8, 9, 11 and the last one.
    EXPECT_EQ(journal.passes(), 23U);
    EXPECT_EQ(journal.feeds(), 23U);
}

}  // namespace
