#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <string_view>

#include "generator.hpp"
#include "host/checks/check.hpp"
#include "host/checks/spec.hpp"
#include "host/checks/suite.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "script.hpp"
#include "steps.hpp"

// CHK-TIME: feeding, the sweep timer, the start limit, and the 15 ms for a lost event.
namespace {

namespace spec = nic::checks::spec;
using nic::Observed;
using nic::checks::CheckId;
using script::arm_and_end;
using script::at_the_sweep;
using script::expect_fail;
using script::expect_pass;
using script::first_pass;
using script::Generator;
using script::Script;
using script::start_steps;
using script::started;
using script::sweep;
using script::woken_by;
using script::write_to;

void fails(Script& s, std::string_view rule, std::uint64_t entry) {
    s.close();
    expect_fail(s, CheckId::time, rule, entry);
}

void passes(Script& s) {
    s.close();
    expect_pass(s);
}

/// Run 9 is an MBOX pass that has not fed yet.
Script unfed() {
    Script s = woken_by({EVENT_MBOX});
    s.clear(EVENT_MBOX);
    s.read(REG_MB_STATE, 0);
    return s;
}

TEST(Feed, IsTheLastAccess) {
    Script read = unfed();
    read.feed();
    const std::uint64_t after = read.read(REG_HW_ID, 0x4E494331);
    read.add(Observed::pass_end);
    fails(read, "LOP-06", after);

    Script twice = unfed();
    twice.feed();
    const std::uint64_t second = twice.end_pass() - 1;
    fails(twice, "LOP-06", second);
}

TEST(Feed, IsNotLeftOut) {
    Script handler = unfed();
    const std::uint64_t end = handler.add(Observed::pass_end);
    fails(handler, "LOP-06", end);

    Script idle = unfed();
    idle.end_pass();
    idle.begin_pass(0);
    const std::uint64_t idle_end = idle.add(Observed::pass_end);
    fails(idle, "LOP-06", idle_end);
}

TEST(Feed, NeedsThePassTime) {
    // Run 9 again, without its read of TIME_US.
    Generator g;
    g.clear_start();
    g.raise(EVENT_MBOX);
    Script& untimed = g.record();
    untimed.add(Observed::wait_end);
    untimed.add(Observed::pass_begin);
    untimed.read(REG_EV_PENDING, 0x40);
    untimed.clear(EVENT_MBOX);
    untimed.read(REG_MB_STATE, 0);
    Script late = untimed;
    const std::uint64_t bad = untimed.feed();
    untimed.add(Observed::pass_end);
    fails(untimed, "LOP-06", bad);

    late.time();
    late.end_pass();
    passes(late);
}

TEST(Feed, BelongsToAPass) {
    Generator g;
    g.start(0);
    const std::uint64_t bad = g.record().feed();
    fails(g.record(), "LOP-06", bad);
}

/// The first sweep has pass time 10,000. The next TIMER event is lost, and MBOX comes at
/// `time_us`. The pass is complete but for the feed.
Script old_sweep(std::uint32_t time_us) {
    Generator g;
    g.clear_start();
    g.run_until(10'100'000);
    g.lose_next(EVENT_TIMER);
    g.run_until(std::uint64_t{time_us} * 1'000);
    g.raise(EVENT_MBOX);
    Script& s = g.record();
    s.wake(0x40);
    s.clear(EVENT_MBOX);
    s.read(REG_MB_STATE, 0);
    return s;
}

TEST(Feed, StopsAtASweepAgeOf50Milliseconds) {
    Script fed = old_sweep(59'999);
    Script starved = fed;
    fed.end_pass();
    passes(fed);
    const std::uint64_t end = starved.add(Observed::pass_end);
    fails(starved, "LOP-06", end);

    Script old = old_sweep(60'000);
    Script wrong = old;
    old.add(Observed::pass_end);
    passes(old);
    const std::uint64_t feed = wrong.feed();
    wrong.add(Observed::pass_end);
    fails(wrong, "LOP-06", feed);
}

/// The CPU start counts as a sweep.
TEST(Feed, TheAgeCountsFromTheStart) {
    for (const std::uint32_t time_us : {49'999U, 50'000U}) {
        Generator g;
        g.clear_start();
        g.lose_next(EVENT_TIMER);
        g.run_until(std::uint64_t{time_us} * 1'000);
        g.raise(EVENT_MBOX);
        Script& s = g.record();
        s.wake(0x40);
        s.clear(EVENT_MBOX);
        s.read(REG_MB_STATE, 0);
        const std::uint64_t feed = s.feed();
        s.add(Observed::pass_end);
        time_us == 49'999 ? passes(s) : fails(s, "LOP-06", feed);
    }
}

Script swept() {
    Script s = at_the_sweep([](Generator&) {});
    sweep(s);
    return s;
}

TEST(SweepTimer, IsArmedForTheNextSweep) {
    for (const std::uint32_t legal : {20'000U, 19'999U, 12'000U}) {
        Script s = swept();
        arm_and_end(s, legal);
        passes(s);
    }
    Script late = swept();
    const std::uint64_t end = arm_and_end(late, 20'001);
    fails(late, "LOP-05", end);

    Script unarmed = swept();
    unarmed.write(REG_TIMER_CMP, 20'000);
    const std::uint64_t off = unarmed.end_pass();
    fails(unarmed, "LOP-05", off);

    // TIMER_CMP still holds the last deadline, so the timer fires at once.
    Script stale = swept();
    stale.write(REG_TIMER_ON, 1);
    stale.at_last_access()->level(REG_TIMER_ON, 0);
    stale.at_last_access()->pending(EVENT_TIMER);
    stale.end_pass();
    passes(stale);
}

/// A TIMER pass without a due sweep arms the timer as well.
TEST(SweepTimer, IsArmedWhenNothingIsDue) {
    Script s = woken_by({EVENT_TIMER});
    s.clear(EVENT_TIMER);
    Script kept = s;
    arm_and_end(s, 10'000);
    passes(s);
    // It is armed from the start sequence. Only arming anew covers a lost clear, but
    // the record shows the same state of the timer, so this is legal here.
    kept.end_pass();
    passes(kept);
}

/// F-111: the timer fires behind the TIME_US read and is cleared with the event.
TEST(SweepTimer, IsArmedWhenItFiredInThePass) {
    for (const bool arms : {true, false}) {
        Generator g;
        g.clear_start();
        g.run_until(9'999'900);
        Script s = g.record();
        s.pending(EVENT_TIMER);
        s.add(Observed::wait_end);
        s.add(Observed::pass_begin);
        s.time();
        s.level(REG_TIMER_ON, 0);
        s.pending(EVENT_TIMER);
        s.read(REG_EV_PENDING, 0x20);
        s.clear(EVENT_TIMER);
        if (arms) {
            s.write(REG_TIMER_CMP, 10'000);
            s.write(REG_TIMER_ON, 1);
            s.at_last_access()->level(REG_TIMER_ON, 0);
            s.at_last_access()->pending(EVENT_TIMER);
        }
        const std::uint64_t end = s.end_pass();
        arms ? passes(s) : fails(s, "LOP-05", end);
    }
}

/// The sweep pass begins 6 us late. The schedule stays.
TEST(SweepTimer, TheScheduleDoesNotDrift) {
    Generator g;
    g.clear_start();
    g.run_until(9'990'000);
    g.raise(EVENT_MBOX);
    Script s = g.record();
    s.wake(0x40);
    s.clear(EVENT_MBOX);
    while (s.now_ns() < 10'006'000) {
        if (s.now_ns() == 10'000'000) {
            s.level(REG_TIMER_ON, 0);
            s.pending(EVENT_TIMER);
        }
        s.read(REG_MB_STATE, 0);
    }
    s.end_pass();
    s.begin_pass(0x20);
    ASSERT_EQ(s.pass_time(), 10'006U);
    s.clear(EVENT_TIMER);
    sweep(s);
    Script drifted = s;
    arm_and_end(s, 20'000);
    passes(s);
    const std::uint64_t end = arm_and_end(drifted, 20'006);
    fails(drifted, "LOP-05", end);
}

TEST(SweepTimer, IsArmedByTheStart) {
    auto steps = start_steps();
    steps.erase(write_to(steps, spec::reg(REG_TIMER_ON)));
    Script unarmed = started(steps);
    std::uint64_t begin = unarmed.next_number();
    first_pass(unarmed);
    fails(unarmed, "LOP-05", begin);

    steps = start_steps();
    write_to(steps, spec::reg(REG_TIMER_CMP))->value = 10'001;
    Script late = started(steps);
    begin = late.next_number();
    first_pass(late);
    fails(late, "LOP-05", begin);
}

/// STA-02 with FW_STATE written at exactly 10 ms, and one access later.
TEST(StartLimit, TenMilliseconds) {
    for (const bool late : {false, true}) {
        auto steps = start_steps();
        // 15 steps, and FW_STATE is the last one.
        const std::size_t extra = 100'000 - 14 + (late ? 1 : 0);
        steps.insert(steps.begin(), extra, steps.front());
        // The start time is behind the extra reads: 9,998.8 or 9,998.9 us.
        write_to(steps, 0x40031000)->value = 9'998;
        write_to(steps, spec::reg(REG_TIMER_CMP))->value = 19'998;
        Script s = started(steps);
        ASSERT_EQ(s.entries().back().time_ns, late ? 10'000'100U : 10'000'000U);
        const std::uint64_t state = s.next_number() - 1;
        first_pass(s);
        late ? fails(s, "STA-02", state) : passes(s);
    }
}

TEST(StartLimit, FwStateIsWritten) {
    auto steps = start_steps();
    steps.pop_back();
    Script s = started(steps);
    const std::uint64_t begin = s.next_number();
    first_pass(s);
    fails(s, "STA-02", begin);
}

/// Loses the LINK event at 4.9 ms. The level changes back at once and that event is lost
/// too, so no sweep finds it and only the time counts.
Generator lost_and_back() {
    Generator g;
    g.clear_start();
    g.run_until(4'900'000);
    g.lose_next(EVENT_LINK);
    g.change_link(false);
    g.lose_next(EVENT_LINK);
    g.change_link(true);
    return g;
}

TEST(LostEvent, FifteenMilliseconds) {
    // The clear is the third access of the pass.
    for (const bool late : {false, true}) {
        Generator g = lost_and_back();
        g.run_until(late ? 19'899'900 : 19'899'800);
        g.raise(EVENT_LINK);
        Script& s = g.record();
        s.wake(0x80);
        const std::uint64_t clear = s.clear(EVENT_LINK);
        ASSERT_EQ(s.entries().back().time_ns, late ? 19'900'100U : 19'900'000U);
        s.read(REG_LINK_STATE, 1);
        s.read(REG_LINK_RATE, 10'000'000);
        script::trace_event(s, EVENT_LINK);
        s.end_pass();
        late ? fails(s, "LOP-05", clear) : passes(s);
    }
}

TEST(LostEvent, IsJudgedOnDemandOnly) {
    Generator g = lost_and_back();
    g.run_until(30'000'000);
    g.record().close();
    expect_pass(g.record(), {.profile = nic::Profile::primary,
                             .options = {},
                             .cpu = nic::checks::Cpu::firmware,
                             .limit_lost_events = false});
}

/// Never served: the next entry behind the limit shows it.
TEST(LostEvent, IsNeverServed) {
    Generator g = lost_and_back();
    g.run_until(20'000'000);
    const std::uint64_t next = g.record().next_number();
    g.run_until(30'000'000);
    fails(g.record(), "LOP-05", next);
}

/// A lost TIMER event ends with the watchdog, and a restart ends the wait of the others.
TEST(LostEvent, Exceptions) {
    Generator timer;
    timer.clear_start();
    timer.lose_next(EVENT_TIMER);
    timer.run_until(40'000'000);
    passes(timer.record());

    Generator restart = lost_and_back();
    restart.run_until(12'000'000);
    restart.start(2);
    restart.run_until(30'000'000);
    passes(restart.record());
}

/// F-105: the sweep reads that the link is down, ignores it, and all is quiet. CHK-LOOP
/// knows it at the end of the sweep. With that check switched off this one decides.
TEST(LostEvent, TheSweepIgnoresTheLevel) {
    Script s = at_the_sweep([](Generator& g) {
        g.run_until(1'000'000);
        g.lose_next(EVENT_LINK);
        g.change_link(false);
    });
    for (const script::Read& level : script::sweep_levels()) {
        s.read(level.offset, level.offset == REG_LINK_STATE ? 0 : level.value);
    }
    const std::uint64_t sweep_end = arm_and_end(s);
    s.begin_pass(0);
    s.end_pass();
    s.add(Observed::wait_begin);
    s.move_to(16'000'100);
    s.pending(EVENT_MBOX);
    const std::uint64_t late = s.next_number() - 1;
    s.wake(0x40);
    s.clear(EVENT_MBOX);
    s.read(REG_MB_STATE, 0);
    s.end_pass();
    s.close();
    expect_fail(s, CheckId::loop, "LOP-05", sweep_end);

    nic::checks::Suite suite{nic::Profile::primary, {}};
    suite.time().limit_lost_events(true);
    suite.leave_out(CheckId::loop);
    for (const auto& entry : s.entries()) {
        suite.observe(entry);
    }
    ASSERT_EQ(suite.violations().size(), 1U) << suite.report();
    EXPECT_EQ(name(suite.violations().front().check), name(CheckId::time));
    EXPECT_EQ(suite.violations().front().rule, "LOP-05");
    EXPECT_EQ(suite.violations().front().entry, late);
}

TEST(LostEvent, TheLongestTimeIsKept) {
    Generator g;
    g.clear_start();
    g.run_until(10'100'000);
    g.lose_next(EVENT_MBOX);
    g.change(EVENT_MBOX);
    g.run_until(25'000'000);
    g.record().close();
    nic::checks::Suite suite{nic::Profile::primary, {}};
    suite.time().limit_lost_events(true);
    for (const auto& entry : g.record().entries()) {
        suite.observe(entry);
    }
    EXPECT_EQ(suite.report(), "");
    // Loss at 10,100 us and a sweep pass from 20,000 us on. It has 35 accesses: 27 levels,
    // 2 pending registers, TIME_US, EV_PENDING, the clear, 2 for the timer, and the feed.
    // The clear is the third access of the next pass: 9,900 + 3.5 + 0.2 us.
    EXPECT_EQ(suite.time().longest_loss_ns(), 9'903'700U);
}

}  // namespace
