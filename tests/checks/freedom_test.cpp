#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "generator.hpp"
#include "host/checks/check.hpp"
#include "host/checks/suite.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"
#include "script.hpp"

// Legal records that differ from the plainest one. A check that rejects one of them
// is wrong, whatever firmware it is meant for.
namespace {

using nic::Observed;
using nic::checks::CheckId;
using script::Generator;
using script::Script;
using script::Setting;
using script::Style;

/// Every violation of the closed record, with the choices that led to it.
void expect_legal(Generator& g, const std::string& what, const Setting& setting = {}) {
    SCOPED_TRACE(what);
    g.record().close();
    script::expect_pass(g.record(), setting);
}

constexpr std::array<std::uint32_t, 7> kChanging = {
    EVENT_FATAL, EVENT_HOST, EVENT_QUEUE, EVENT_CTRL, EVENT_TABLE, EVENT_MBOX, EVENT_LINK};

/// 45 ms with every kind of event: each change alone, all at once, each one lost, and
/// one restart while the CPU waits.
void play(Generator& g, std::uint32_t queues) {
    g.clear_start();
    std::uint64_t at_ns = 0;
    for (const std::uint32_t event : kChanging) {
        at_ns += 700'000;
        g.run_until(at_ns);
        g.change(event);
        g.settle();
    }
    g.run_until(11'000'000);
    for (const std::uint32_t event : kChanging) {
        g.raise(event == EVENT_QUEUE ? EVENT_HOST : event);
    }
    for (std::uint32_t queue = 0; queue < queues; ++queue) {
        g.enable(queue, queue % 2 == 0);
    }
    g.settle();
    g.run_until(21'000'000);
    for (const std::uint32_t event : {EVENT_FATAL, EVENT_QUEUE, EVENT_TABLE, EVENT_LINK}) {
        g.lose_next(event);
        g.change(event);
    }
    g.run_until(31'500'000);
    g.start(2);
    g.run_until(33'000'000);
    g.raise(EVENT_TIMER);
    g.raise_queue(1);
    g.run_until(45'000'000);
}

std::vector<Style> single_freedoms() {
    std::vector<Style> styles;
    const auto with = [&](auto set) {
        Style style;
        set(style);
        styles.push_back(style);
    };
    with([](Style&) {});
    with([](Style& s) { s.time_read = Style::TimeRead::after_events; });
    with([](Style& s) { s.time_read = Style::TimeRead::last; });
    with([](Style& s) { s.pending_read = Style::PendingRead::after_each; });
    with([](Style& s) { s.pending_read = Style::PendingRead::only_if_different; });
    with([](Style& s) { s.shuffled_reads = true; });
    with([](Style& s) { s.extra_reads = true; });
    with([](Style& s) { s.rewrites_status = true; });
    with([](Style& s) { s.rewrites_magic = true; });
    with([](Style& s) { s.writes_queue_bit = true; });
    with([](Style& s) { s.pending_before_level = true; });
    with([](Style& s) { s.no_empty_waits = true; });
    with([](Style& s) { s.early_deadlines = true; });
    return styles;
}

TEST(Freedom, EachAlone) {
    for (const Style& style : single_freedoms()) {
        Generator g{style};
        play(g, 9);
        expect_legal(g, describe(style));
    }
}

TEST(Freedom, Combined) {
    for (std::uint64_t seed = 1; seed <= 100; ++seed) {
        Generator g{script::style_of(seed)};
        play(g, 9);
        expect_legal(g, describe(script::style_of(seed)));
    }
}

TEST(Freedom, SmallProfile) {
    Setting small;
    small.profile = nic::Profile::small;
    for (std::uint64_t seed = 1; seed <= 30; ++seed) {
        Generator g{script::style_of(seed), 0, nic::Profile::small};
        play(g, 5);
        expect_legal(g, describe(script::style_of(seed)), small);
    }
}

/// TIME_US passes from 0xFFFFFFFF to 0 in the start sequence, shortly before the first
/// sweep, in the sweep pass, and between two sweeps.
TEST(Freedom, TheClockWraps) {
    for (const std::uint32_t before_us : {1U, 2U, 5U, 16U, 9'990U, 10'000U, 10'002U, 15'000U}) {
        for (std::uint64_t seed = 1; seed <= 6; ++seed) {
            Setting setting;
            setting.options.time_us = 0U - before_us;
            Generator g{script::style_of(seed), setting.options.time_us};
            play(g, 9);
            expect_legal(g, std::to_string(before_us) + " us, " + describe(script::style_of(seed)),
                         setting);
        }
    }
}

/// A CPU restart before every access of the clear start, one record for each. The one
/// before access n is also the one behind access n - 1.
TEST(Freedom, ARestartAnywhere) {
    Generator whole;
    whole.clear_start();
    const std::uint64_t accesses = whole.accesses();
    ASSERT_GT(accesses, 80U);
    for (std::uint64_t access = 0; access <= accesses; ++access) {
        Generator g{script::style_of(access % 8)};
        g.restart_before = access;
        g.clear_start();
        g.change_link(false);
        g.run_until(12'000'000);
        expect_legal(g, "restart before access " + std::to_string(access));
    }
}

/// The same in the sweep pass and the pass behind it.
TEST(Freedom, ARestartInTheSweep) {
    Generator until;
    until.clear_start();
    until.run_until(9'900'000);
    const std::uint64_t before = until.accesses();
    for (std::uint64_t access = before; access < before + 45; ++access) {
        Generator g;
        g.restart_before = access;
        g.clear_start();
        g.run_until(9'900'000);
        g.lose_next(EVENT_MBOX);
        g.change(EVENT_MBOX);
        g.run_until(25'000'000);
        EXPECT_FALSE(g.restart_before) << access;
        expect_legal(g, "restart before access " + std::to_string(access));
    }
}

/// W-RAC-12: the change comes in the instant of the clear, behind it.
TEST(Freedom, AChangeInTheInstantOfTheClear) {
    for (const std::uint32_t event : kChanging) {
        for (std::uint64_t seed = 1; seed <= 10; ++seed) {
            Generator g{script::style_of(seed)};
            g.clear_start();
            bool once = true;
            g.after_clear = [&](std::uint32_t served) {
                if (once && served == event) {
                    once = false;
                    g.change(event);
                }
            };
            event == EVENT_QUEUE ? g.raise_queue(0) : g.raise(event);
            g.settle();
            EXPECT_FALSE(once);
            g.run_until(12'000'000);
            expect_legal(g, std::to_string(event) + ", " + describe(script::style_of(seed)));
        }
    }
}

/// W-LOP-14: every event that can be lost, right before the sweep and long before it.
TEST(Freedom, ALostEvent) {
    for (const std::uint32_t event : kChanging) {
        for (const std::uint64_t at_ns : {10'100'000U, 19'999'900U}) {
            for (std::uint64_t seed = 1; seed <= 10; ++seed) {
                Generator g{script::style_of(seed)};
                g.clear_start();
                g.run_until(at_ns);
                g.lose_next(event);
                g.change(event);
                g.run_until(32'000'000);
                expect_legal(g, std::to_string(event) + ", " + describe(script::style_of(seed)));
            }
        }
    }
}

/// The run may end at any point where no pass is open, also in a wait.
TEST(Freedom, TheEndOfARun) {
    Generator waiting;
    waiting.clear_start();
    Script marked = waiting.record();
    waiting.run_until(5'000'000);
    expect_legal(waiting, "in a wait");
    marked.add(Observed::wait_end);
    marked.close();
    script::expect_pass(marked);

    Generator busy;
    busy.start(0);
    busy.pass();
    expect_legal(busy, "between two passes");
}

/// None of the runs above would show a check that never looks.
TEST(Freedom, EveryCheckHadSomethingToJudge) {
    Generator g;
    play(g, 9);
    g.record().close();
    nic::checks::Suite suite{nic::Profile::primary, {}};
    for (const auto& entry : g.record().entries()) {
        suite.observe(entry);
    }
    suite.finish(script::tally_of(g.record().entries()));
    EXPECT_EQ(suite.idle_checks({CheckId::harness, CheckId::registers, CheckId::loop, CheckId::time,
                                 CheckId::trace, CheckId::host, CheckId::restart}),
              "");

    const nic::checks::Suite unused{nic::Profile::primary, {}};
    EXPECT_NE(unused.idle_checks({CheckId::loop}), "");
}

}  // namespace
