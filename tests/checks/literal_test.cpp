#include <gtest/gtest.h>

#include <cstdint>
#include <functional>
#include <vector>

#include "generator.hpp"
#include "host/checks/journal.hpp"
#include "host/checks/spec.hpp"
#include "host/checks/suite.hpp"
#include "interface/registers.h"
#include "script.hpp"

// The literal values of docs/verification/stage-1.md, compared with records that the
// generator writes from the rules. This finds an error in the hand-made values.
namespace {

namespace spec = nic::checks::spec;
using nic::checks::PassRecord;
using nic::checks::Suite;
using script::Generator;
using Events = std::vector<std::uint32_t>;

/// Closes the record, expects no violation and returns the passes of the first start.
std::vector<PassRecord> passes_of(Generator& g) {
    g.record().close();
    Suite suite{nic::Profile::primary, {}};
    for (const auto& entry : g.record().entries()) {
        suite.observe(entry);
    }
    suite.finish(script::tally_of(g.record().entries()));
    EXPECT_EQ(suite.report(), "");
    return suite.journal().starts()[0].passes;
}

Events events(const std::vector<PassRecord>& passes, std::uint64_t first, std::uint64_t last) {
    return nic::checks::StartRecord{.cause = 0, .time_ns = 0, .sequence = {}, .passes = passes}
        .events(first, last);
}

PassRecord run(const std::vector<PassRecord>& passes, std::uint64_t number) {
    for (const PassRecord& pass : passes) {
        if (pass.run == number) {
            return pass;
        }
    }
    ADD_FAILURE() << "no run " << number;
    return {};
}

void raise(Generator& g, std::uint32_t event) {
    event == EVENT_QUEUE ? g.raise_queue(0) : g.raise(event);
}

TEST(Literal, W_LOP_01) {
    for (const bool again : {false, true}) {
        Generator g;
        g.clear_start();
        for (const std::uint32_t event : {0U, 1U, 2U, 3U, 4U, 6U, 7U}) {
            raise(g, event);
        }
        if (again) {
            g.pass();
            g.pass();
            g.raise(EVENT_HOST);
        }
        g.settle();
        const auto passes = passes_of(g);
        if (again) {
            EXPECT_EQ(events(passes, 9, 100), (Events{0, 1, 1, 2, 3, 4, 6, 7}));
            continue;
        }
        EXPECT_EQ(events(passes, 9, 100), (Events{0, 1, 2, 3, 4, 6, 7}));
        const Events pending = {0xDF, 0xDE, 0xDC, 0xD8, 0xD0, 0xC0, 0x80};
        for (std::uint64_t i = 0; i < pending.size(); ++i) {
            EXPECT_EQ(run(passes, 9 + i).pending, pending.at(i)) << i;
        }
        EXPECT_EQ(run(passes, 11).queues, 0x001U);
    }
}

TEST(Literal, W_LOP_02_FromPowerOn) {
    Generator g;
    g.after_clear = [&g](std::uint32_t event) { raise(g, event); };
    g.start(0);
    const std::uint64_t every = spec::rotating_every();
    for (std::uint64_t i = 0; i < 8 * every; ++i) {
        g.pass();
    }
    const auto passes = passes_of(g);
    for (std::uint64_t number = 1; number <= 8 * every; ++number) {
        EXPECT_EQ(run(passes, number).event, number % every == 0 ? (number / every) - 1 : 0)
            << number;
    }
    EXPECT_EQ(run(passes, 3 * every).queues, 0x1FFU);
}

TEST(Literal, W_LOP_02_Few) {
    struct Case {
        Events kept;
        Events rotating;  ///< The first four rotating runs behind run 8.
    };
    const std::vector<Case> cases = {{.kept = {2, 5, 6}, .rotating = {2, 5, 6, 2}},
                                     {.kept = {2, 7}, .rotating = {2, 7, 2, 7}},
                                     {.kept = {2}, .rotating = {2, 2, 2, 2}},
                                     {.kept = {7}, .rotating = {7, 7, 7, 7}}};
    const std::uint64_t every = spec::rotating_every();
    // The clear start has 8 runs, so it holds the first two of them if every 4th rotates.
    const std::uint64_t before = 8 / every;
    const std::uint64_t last = (before + 4) * every;
    for (const Case& row : cases) {
        Generator g;
        g.clear_start();
        for (const std::uint32_t event : row.kept) {
            raise(g, event);
        }
        g.after_clear = [&g](std::uint32_t event) { raise(g, event); };
        for (std::uint64_t i = 9; i <= last; ++i) {
            g.pass();
        }
        const auto passes = passes_of(g);
        for (std::uint64_t number = 9; number <= last; ++number) {
            EXPECT_EQ(run(passes, number).event,
                      number % every == 0 ? row.rotating.at((number / every) - before - 1)
                                          : row.kept.front())
                << number;
        }
    }
}

TEST(Literal, W_LOP_03_Idle) {
    Generator g;
    g.clear_start();
    g.run_until(1'000'000'000);
    const auto passes = passes_of(g);
    std::uint64_t sweeps = 0;
    for (const PassRecord& pass : passes) {
        sweeps += pass.swept ? 1 : 0;
    }
    EXPECT_TRUE(sweeps == 99 || sweeps == 100) << sweeps;
    EXPECT_LE(passes.size(), 1'200U);
}

TEST(Literal, W_LOP_14_HiddenQueue) {
    for (const bool lost : {false, true}) {
        Generator g;
        g.clear_start();
        g.run_until(10'100'000);
        if (lost) {
            g.lose_next(EVENT_QUEUE);
        }
        g.enable(1, true);
        g.after_clear = [&g, done = false](std::uint32_t event) mutable {
            if (!done && event == EVENT_TIMER) {
                done = true;
                g.raise_queue(0);
            }
        };
        g.run_until(25'000'000);
        const auto passes = passes_of(g);
        if (lost) {
            EXPECT_TRUE(run(passes, 10).swept);
            EXPECT_EQ(run(passes, 11).pending, 0x04U);
            EXPECT_EQ(run(passes, 11).read(spec::reg(REG_QUEUE_PENDING)), 0x001U);
            EXPECT_EQ(run(passes, 11).queues, 0x1FFU);
        } else {
            EXPECT_EQ(run(passes, 10).queues, 0x002U);
            EXPECT_TRUE(run(passes, 11).swept);
            EXPECT_EQ(run(passes, 12).queues, 0x001U);
        }
    }
}

TEST(Literal, W_LOP_17) {
    struct Case {
        std::uint32_t event;
        std::uint32_t address;
        std::uint32_t value;
        std::function<void(Generator&)> change;
        std::function<void(Generator&)> prepare;
    };
    const std::vector<Case> cases = {{.event = EVENT_LINK,
                                      .address = spec::reg(REG_LINK_RATE),
                                      .value = 1'000'000,
                                      .change = [](Generator& g) { g.change_rate(1'000'000); },
                                      .prepare = {}},
                                     {.event = EVENT_LINK,
                                      .address = spec::reg(REG_LINK_STATE),
                                      .value = 1,
                                      .change = [](Generator& g) { g.change_link(true); },
                                      .prepare = [](Generator& g) { g.change_link(false); }},
                                     {.event = EVENT_HOST,
                                      .address = spec::reg(REG_HOST_STATE),
                                      .value = 1,
                                      .change = [](Generator& g) { g.request_reset(); },
                                      .prepare = {}},
                                     {.event = EVENT_TABLE,
                                      .address = spec::reg(REG_TBL_OLDEST),
                                      .value = 0,
                                      .change = [](Generator& g) { g.change(EVENT_TABLE); },
                                      .prepare = [](Generator& g) { g.change(EVENT_TABLE); }},
                                     {.event = EVENT_QUEUE,
                                      .address = 0x40000208,
                                      .value = 0,
                                      .change = [](Generator& g) { g.enable(0, false); },
                                      .prepare = [](Generator& g) { g.enable(0, true); }},
                                     {.event = EVENT_QUEUE,
                                      .address = 0x400003C8,
                                      .value = 1,
                                      .change = [](Generator& g) { g.enable(7, true); },
                                      .prepare = {}}};
    for (const Case& row : cases) {
        for (const bool lost : {false, true}) {
            Generator g;
            g.clear_start();
            if (row.prepare) {
                g.run_until(1'000'000);
                row.prepare(g);
            }
            g.run_until(10'100'000);
            if (lost) {
                g.lose_next(row.event);
            }
            row.change(g);
            g.run_until(30'000'000);
            const auto passes = passes_of(g);
            // Run 9 or 10 is the first sweep. Lost, the second one comes before the service.
            const std::uint64_t first = (row.prepare ? 11 : 10) + (lost ? 1 : 0);
            EXPECT_EQ(run(passes, first - 1).swept, true);
            EXPECT_EQ(run(passes, first).event, row.event);
            EXPECT_EQ(run(passes, first).read(row.address), row.value);
            EXPECT_EQ(run(passes, first).pending, lost ? 0 : 1U << row.event);
        }
    }
}

/// The generator reads the time first, so the timer fires behind it and before the
/// clear if the pass begins one or two accesses before.
TEST(Literal, W_LOP_18) {
    for (std::uint64_t accesses = 1; accesses <= 16; ++accesses) {
        Generator g;
        g.clear_start();
        g.run_until(10'000'000 - (accesses * 100));
        g.raise(EVENT_TIMER);
        g.run_until(30'100'000);
        const auto passes = passes_of(g);
        EXPECT_EQ(run(passes, 9).event, EVENT_TIMER);
        EXPECT_FALSE(run(passes, 9).swept);
        Events sweeps;
        for (const PassRecord& pass : passes) {
            if (pass.swept) {
                sweeps.push_back(pass.time.value_or(0));
            }
        }
        EXPECT_EQ(sweeps, (Events{10'000, 20'000, 30'000})) << accesses;
    }
}

TEST(Literal, W_LOP_16) {
    Generator g;
    g.clear_start();
    for (const std::uint32_t event : {1U, 7U, 5U, 4U}) {
        g.raise(event);
        g.settle();
    }
    EXPECT_EQ(g.trace_count(), 6U);
    const auto passes = passes_of(g);
    EXPECT_EQ(events(passes, 9, 100), (Events{1, 7, 5, 4}));
    EXPECT_EQ(run(passes, 9).written(0x40031024), Events{0x0001FF02});
    EXPECT_EQ(run(passes, 10).written(0x4003102C), Events{0x0007FF02});
}

TEST(Literal, W_RAC_12) {
    struct Case {
        std::uint32_t event;
        std::uint32_t offset;
        std::uint32_t value;
    };
    const std::vector<Case> cases = {
        {.event = EVENT_HOST, .offset = REG_HOST_STATE, .value = 2},
        {.event = EVENT_CTRL, .offset = REG_CC_STATE, .value = 0x00020001},
        {.event = EVENT_TABLE, .offset = REG_TBL_OLDEST, .value = 0xFFFFFFFF},
        {.event = EVENT_MBOX, .offset = REG_MB_STATE, .value = 0x00140001},
        {.event = EVENT_LINK, .offset = REG_LINK_STATE, .value = 0}};
    for (const Case& row : cases) {
        Generator g;
        g.clear_start();
        g.raise(row.event);
        bool changed = false;
        g.after_clear = [&](std::uint32_t event) {
            if (!changed && event == row.event) {
                changed = true;
                g.change(event);
            }
        };
        g.settle();
        const auto passes = passes_of(g);
        EXPECT_EQ(events(passes, 9, 100), (Events{row.event, row.event}));
        EXPECT_EQ(run(passes, 9).read(spec::reg(row.offset)), row.value);
        EXPECT_EQ(run(passes, 10).pending, 1U << row.event);
        EXPECT_EQ(run(passes, 10).read(spec::reg(row.offset)), row.value);
    }
}

}  // namespace
