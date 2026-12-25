#include <gtest/gtest.h>

#include <array>
#include <cstdint>

#include "generator.hpp"
#include "host/checks/check.hpp"
#include "host/checks/limits.hpp"
#include "host/checks/record_check.hpp"
#include "host/checks/spec.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "script.hpp"

// CHK-REG on records without firmware, except where a wait or a pass matters.
namespace {

namespace spec = nic::checks::spec;
using nic::Observed;
using nic::checks::CheckId;
using script::expect_fail;
using script::expect_pass;
using script::Generator;
using script::Script;
using script::Setting;

const Setting kDevice{.options = {}, .cpu = nic::checks::Cpu::test};

/// Closes the record and expects this violation at `entry`.
void fails(Script& s, std::uint64_t entry, std::string_view rule) {
    s.close();
    expect_fail(s, CheckId::registers, rule, entry, kDevice);
}

void passes(Script& s, const Setting& setting = kDevice) {
    s.close();
    expect_pass(s, setting);
}

Script powered_on() {
    Script s;
    s.start(0);
    return s;
}

TEST(Registers, PowerOnValues) {
    Script s = powered_on();
    s.read(REG_HW_ID, 0x4E494331);
    s.read(REG_HW_CAPS, 0x20100104);
    s.read(REG_START_CAUSE, 0);
    s.read(REG_BOOT_COUNT, 1);
    s.read(REG_TIME_US, 0);
    s.read(REG_TIME_S, 0);
    s.read(REG_EV_PENDING, 0xDF);
    s.read(REG_QUEUE_PENDING, 0x1FF);
    s.read(REG_LINK_STATE, 1);
    s.read(REG_LINK_RATE, 10'000'000);
    s.read(REG_TIME_US, 1);
    passes(s);

    Script small = powered_on();
    small.read(REG_HW_CAPS, 0x02020102);
    small.read(REG_QUEUE_PENDING, 0x1F);
    small.read(REG_LINK_RATE, 1'000'000);
    passes(small, {.profile = nic::Profile::small, .options = {}, .cpu = nic::checks::Cpu::test});
}

TEST(Registers, AWrongValueIsReportedAtItsRead) {
    struct Case {
        std::uint32_t offset;
        std::uint32_t value;
    };
    for (const auto& [offset, value] :
         {Case{.offset = REG_HW_ID, .value = 0x4E494332}, Case{.offset = REG_TIME_US, .value = 1},
          Case{.offset = REG_EV_PENDING, .value = 0xFF},  // DEV-06: a start clears TIMER
          Case{.offset = REG_EV_PENDING, .value = 0},
          Case{.offset = REG_QUEUE_PENDING, .value = 0x0FF},
          Case{.offset = REG_BOOT_COUNT, .value = 0}, Case{.offset = REG_LINK_STATE, .value = 0},
          Case{.offset = REG_Q_HOST + REG_QUEUE_BASE + (8 * 0x40), .value = 1}}) {
        Script s = powered_on();
        fails(s, s.read(offset, value), "register contents");
    }
}

TEST(Registers, WritesTakeEffect) {
    Script s = powered_on();
    s.write(REG_FEAT_OFFER_LOW, 5);
    s.read(REG_FEAT_OFFER_LOW, 5);
    s.write(REG_EV_PENDING, 0x05);  // QUEUE is read-only here
    s.read(REG_EV_PENDING, 0xDE);
    s.write(REG_QUEUE_PENDING, 0x1FE);
    s.read(REG_EV_PENDING, 0xDE);
    s.write(REG_QUEUE_PENDING, 0xFFFFFFFF);
    s.read(REG_EV_PENDING, 0xDA);
    s.write(REG_FW_STATE, 1);
    s.write(REG_FW_STATE, 9);  // an unlisted value is ignored
    s.read(REG_FW_STATE, 1);
    s.read_at(0x40030000, 0xDEADBEEF);
    s.read_at(0x40030000, 0xDEADBEEF);
    s.write_at(0x40030000, 7);
    s.read_at(0x40030000, 7);
    Script kept = s;
    passes(s);

    fails(kept, kept.read_at(0x40030000, 0xDEADBEEF), "register contents");
}

TEST(Registers, ACpuStartKeepsEverythingButDev03) {
    Script s = powered_on();
    s.write(REG_FEAT_OFFER_LOW, 5);
    s.write(REG_TIMER_CMP, 77);
    s.write(REG_TIMER_ON, 1);
    s.write(REG_FW_STATE, 1);
    s.write(REG_EV_PENDING, 0xFF);
    s.write(REG_QUEUE_PENDING, 0x1FF);
    s.start(2);
    s.read(REG_START_CAUSE, 2);
    s.read(REG_BOOT_COUNT, 2);
    s.read(REG_FEAT_OFFER_LOW, 5);
    s.read(REG_TIMER_CMP, 77);
    s.read(REG_TIMER_ON, 0);
    s.read(REG_FW_STATE, 0);
    s.read(REG_EV_PENDING, 0xDF);
    s.read(REG_QUEUE_PENDING, 0x1FF);
    s.move_to(90'000);
    s.read(REG_EV_PENDING, 0xDF);  // the timer does not fire
    passes(s);
}

/// M-69: the timer of the old start fires in the new one.
TEST(Registers, ACpuStartDisarmsTheTimer) {
    Script s = powered_on();
    s.write(REG_TIMER_CMP, 1);
    s.write(REG_TIMER_ON, 1);
    s.move_to(900);
    s.start(2);
    s.read(REG_HW_ID, 0x4E494331);
    Script fires = s;
    s.read(REG_EV_PENDING, 0xDF);
    passes(s);
    fails(fires, fires.level(REG_TIMER_ON, 0), "DEV-01");
}

TEST(Registers, StartCauses) {
    Script s;
    fails(s, s.start(1), "START_CAUSE");
    Script again = powered_on();
    fails(again, again.start(0), "START_CAUSE");
    Script unknown = powered_on();
    fails(unknown, unknown.start(4), "START_CAUSE");
}

TEST(Registers, WritesThatRestartTheCpu) {
    Script s = powered_on();
    s.write(REG_SW_RESTART, 1);  // ignored
    s.write(REG_SW_RESTART, 0x52535430);
    s.start(2);
    s.write(REG_PANIC, 0);
    s.start(3);
    s.read(REG_START_CAUSE, 3);
    passes(s);

    Script ignored = powered_on();
    ignored.write(REG_SW_RESTART, 0x52535430);
    fails(ignored, ignored.read(REG_HW_ID, 0x4E494331), "SW_RESTART, PANIC");

    Script other = powered_on();
    other.write(REG_PANIC, 0);
    fails(other, other.start(2), "SW_RESTART, PANIC");
}

/// W-LOP-08: 16 us before the wrap to 16 us after it.
Script armed_across_the_wrap() {
    Script s{0xFFFFFFF0};
    s.start(0);
    s.write(REG_TIMER_CMP, 0x10);
    s.write(REG_TIMER_ON, 1);
    return s;
}

const Setting kWrap{.options = {.time_us = 0xFFFFFFF0,
                                .hw_id = {},
                                .interface_version = {},
                                .retained_seed = 0,
                                .state_fill = 0xA5},
                    .cpu = nic::checks::Cpu::test};

TEST(Timer, FiresOnceAcrossTheWrap) {
    Script s = armed_across_the_wrap();
    s.move_to(31'900);
    s.read(REG_EV_PENDING, 0xDF);
    s.level(REG_TIMER_ON, 0);
    s.pending(EVENT_TIMER);
    s.read(REG_EV_PENDING, 0xFF);
    s.read(REG_TIMER_ON, 0);
    s.write(REG_EV_PENDING, 0x20);
    s.move_to(1'000'000);
    s.read(REG_EV_PENDING, 0xDF);
    passes(s, kWrap);
}

TEST(Timer, OneMicrosecondEarlyOrLate) {
    Script early = armed_across_the_wrap();
    early.move_to(31'000);
    const std::uint64_t fired_early = early.level(REG_TIMER_ON, 0);
    early.pending(EVENT_TIMER);
    early.close();
    expect_fail(early, CheckId::registers, "DEV-01", fired_early, kWrap);

    Script late = armed_across_the_wrap();
    late.move_to(33'000);
    const std::uint64_t fired_late = late.level(REG_TIMER_ON, 0);
    late.pending(EVENT_TIMER);
    late.close();
    expect_fail(late, CheckId::registers, "DEV-01", fired_late, kWrap);
}

TEST(Timer, NotFiredWhenAnAccessComesAtTheDueTime) {
    Script s = armed_across_the_wrap();
    s.move_to(32'000);
    const std::uint64_t bad = s.read(REG_TIME_US, 0x10);
    s.close();
    expect_fail(s, CheckId::registers, "DEV-01", bad, kWrap);
}

/// Host writes come first at the same time (BEH-01).
TEST(Timer, AHostChangeAtTheDueTimeMayComeFirst) {
    Script s = armed_across_the_wrap();
    s.move_to(32'000);
    s.level(REG_LINK_STATE, 0);
    s.pending(EVENT_LINK);
    s.level(REG_TIMER_ON, 0);
    s.pending(EVENT_TIMER);
    s.read(REG_LINK_STATE, 0);
    passes(s, kWrap);
}

/// W-LOP-09: the difference is one above, at, and one below the half range.
TEST(Timer, SignedDifference) {
    const Setting at_1000{.options = {.time_us = 1'000,
                                      .hw_id = {},
                                      .interface_version = {},
                                      .retained_seed = 0,
                                      .state_fill = 0xA5},
                          .cpu = nic::checks::Cpu::test};
    for (const std::uint32_t compare : {0x800003E7U, 0x800003E8U}) {
        Script s{1'000};
        s.start(0);
        s.write(REG_TIMER_CMP, compare);
        s.write(REG_TIMER_ON, 1);
        Script fired = s;
        s.move_to(10'000);
        s.read(REG_TIMER_ON, 1);
        passes(s, at_1000);

        const std::uint64_t bad = fired.at_last_access()->level(REG_TIMER_ON, 0);
        fired.at_last_access()->pending(EVENT_TIMER);
        fired.close();
        expect_fail(fired, CheckId::registers, "DEV-01", bad, at_1000);
    }
    Script s{1'000};
    s.start(0);
    s.write(REG_TIMER_CMP, 0x800003E9);
    s.write(REG_TIMER_ON, 1);
    Script silent = s;
    s.at_last_access()->level(REG_TIMER_ON, 0);
    s.at_last_access()->pending(EVENT_TIMER);
    s.read(REG_TIMER_ON, 0);
    passes(s, at_1000);

    const std::uint64_t bad = silent.read(REG_TIMER_ON, 1);
    silent.close();
    expect_fail(silent, CheckId::registers, "DEV-01", bad, at_1000);
}

TEST(Timer, FiresOnlyWhenArmed) {
    Script s = powered_on();
    s.write(REG_TIMER_CMP, 0);
    const std::uint64_t bad = s.level(REG_TIMER_ON, 0);
    s.pending(EVENT_TIMER);
    fails(s, bad, "DEV-01");
}

/// DEV-04, for the level of every event. The order of the entries is free.
TEST(Events, AChangeOfLevelSetsItsBit) {
    struct Case {
        std::uint32_t event;
        std::uint32_t offset;
        std::uint32_t value;
    };
    static constexpr auto kCases =
        std::to_array<Case>({{.event = EVENT_FATAL, .offset = REG_ERR_STICKY, .value = 1},
                             {.event = EVENT_HOST, .offset = REG_HOST_STATE, .value = 2},
                             {.event = EVENT_CTRL, .offset = REG_CC_STATE, .value = 0x20001},
                             {.event = EVENT_CTRL, .offset = REG_CC_SEQ, .value = 1},
                             {.event = EVENT_TABLE, .offset = REG_TBL_OLDEST, .value = 0xFFFFFFFF},
                             {.event = EVENT_MBOX, .offset = REG_MB_STATE, .value = 0x140001},
                             {.event = EVENT_LINK, .offset = REG_LINK_STATE, .value = 0},
                             {.event = EVENT_LINK, .offset = REG_LINK_RATE, .value = 1'000'000}});
    for (const Case& change : kCases) {
        Script before = powered_on();
        before.pending(change.event);
        before.level(change.offset, change.value);
        before.read(change.offset, change.value);
        passes(before);

        Script lost = powered_on();
        lost.level(change.offset, change.value);
        lost.add(Observed::lost, spec::reg(REG_EV_PENDING), spec::bit(change.event));
        lost.read(change.offset, change.value);
        passes(lost);

        Script silent = powered_on();
        silent.level(change.offset, change.value);
        fails(silent, silent.read(change.offset, change.value), "DEV-04");

        Script other = powered_on();
        other.level(change.offset, change.value);
        other.pending(change.event == EVENT_HOST ? EVENT_LINK : EVENT_HOST);
        fails(other, other.read(change.offset, change.value), "DEV-04");
    }
}

/// The limits of docs/spec, each with the nearest value on both sides.
TEST(Levels, OnlyPossibleValues) {
    struct Case {
        std::uint32_t offset;
        std::uint32_t possible;
        std::uint32_t impossible;
    };
    static constexpr std::uint32_t kLastState =
        REG_QUEUE_BASE + (8 * REG_QUEUE_STRIDE) + REG_Q_STATE;
    static constexpr std::uint32_t kLastHost = REG_QUEUE_BASE + (8 * REG_QUEUE_STRIDE) + REG_Q_HOST;
    static constexpr auto kCases = std::to_array<Case>({
        // 20 to 256 bytes, no other flag
        {.offset = REG_MB_STATE, .possible = 0x00140001, .impossible = 0x00130001},
        {.offset = REG_MB_STATE, .possible = 0x01000001, .impossible = 0x01010001},
        {.offset = REG_MB_STATE, .possible = 0, .impossible = 0x00140003},
        // 2 to 4,096 bytes, truncated only if the window is full
        {.offset = REG_CC_STATE, .possible = 0x00020001, .impossible = 0x00010001},
        {.offset = REG_CC_STATE, .possible = 0x10000001, .impossible = 0x10010001},
        {.offset = REG_CC_STATE, .possible = 0x10000003, .impossible = 0x0FFF0003},
        {.offset = REG_CC_STATE, .possible = 0, .impossible = 0x00020005},
        {.offset = REG_CC_STATE, .possible = 0x00020000, .impossible = 0x10000002},
        {.offset = REG_HOST_STATE, .possible = 2, .impossible = 3},
        {.offset = REG_HOST_STATE, .possible = 1, .impossible = 4},
        {.offset = REG_LINK_STATE, .possible = 1, .impossible = 2},
        {.offset = REG_LINK_RATE, .possible = 1'000'000, .impossible = 999'999},
        {.offset = REG_ERR_STICKY, .possible = 0x3F, .impossible = 0x40},
        {.offset = REG_FEAT_DRIVER_LOW, .possible = 0x00CF0020, .impossible = 0x00CF0021},
        {.offset = REG_FEAT_DRIVER_HIGH, .possible = 0x10200001, .impossible = 0x10200003},
        {.offset = kLastState, .possible = 5, .impossible = 6},
        {.offset = kLastHost, .possible = 1, .impossible = 2},
    });
    for (const Case& row : kCases) {
        EXPECT_FALSE(nic::checks::possible_instead(row.offset, row.possible,
                                                   spec::numbers(nic::Profile::primary)))
            << row.offset << " = " << row.possible;
        Script s = powered_on();
        fails(s, s.level(row.offset, row.impossible), "possible values");
    }
}

TEST(Events, AQueueSetsItsOwnBit) {
    Script s = powered_on();
    s.level(REG_QUEUE_BASE + (3 * REG_QUEUE_STRIDE) + REG_Q_HOST, 1);
    s.pending_queue(3);
    passes(s);

    Script wrong = powered_on();
    wrong.level(REG_QUEUE_BASE + (3 * REG_QUEUE_STRIDE) + REG_Q_HOST, 1);
    wrong.pending_queue(2);
    fails(wrong, wrong.read(REG_HW_ID, 0x4E494331), "DEV-04");
}

/// "The hardware sets a bit at every change of the level", and the level of FATAL is
/// "ERR_STICKY not 0". One more bit may set the event or not.
TEST(Events, OneMoreMisuseBitMaySetFatal) {
    for (const bool sets : {false, true}) {
        Script s = powered_on();
        s.level(REG_ERR_STICKY, 1);
        s.pending(EVENT_FATAL);
        s.read(REG_ERR_STICKY, 1);
        s.level(REG_ERR_STICKY, 3);
        if (sets) {
            s.pending(EVENT_FATAL);
        }
        s.read(REG_ERR_STICKY, 3);
        s.write(REG_ERR_STICKY, 1);
        s.read(REG_ERR_STICKY, 2);
        passes(s);
    }
}

/// M-35: the change comes after the clear, in its instant, and must survive.
TEST(Events, AChangeInTheInstantOfTheClear) {
    Script s = powered_on();
    s.write(REG_EV_PENDING, 0x80);
    s.at_last_access()->level(REG_LINK_STATE, 0);
    s.at_last_access()->pending(EVENT_LINK);
    Script erased = s;
    s.read(REG_EV_PENDING, 0xDF);
    passes(s);
    fails(erased, erased.read(REG_EV_PENDING, 0x5F), "register contents");
}

TEST(Events, ALostBitStaysAsItIs) {
    Script s = powered_on();
    s.write(REG_EV_PENDING, 0x80);
    s.level(REG_LINK_STATE, 0);
    s.add(Observed::lost, spec::reg(REG_EV_PENDING), 0x80);
    Script set = s;
    s.read(REG_EV_PENDING, 0x5F);
    passes(s);
    fails(set, set.read(REG_EV_PENDING, 0xDF), "register contents");
}

TEST(Events, BitsThatDoNotExist) {
    Script none = powered_on();
    fails(none, none.add(Observed::pending, spec::reg(REG_EV_PENDING), 0), "record");
    Script high = powered_on();
    fails(high, high.add(Observed::pending, spec::reg(REG_EV_PENDING), 0x100), "record");
    Script queue = powered_on();
    fails(queue, queue.pending_queue(9), "record");
    Script elsewhere = powered_on();
    fails(elsewhere, elsewhere.add(Observed::lost, spec::reg(REG_LINK_STATE), 1), "record");
    Script time = powered_on();
    fails(time, time.level(REG_TIME_US, 1), "record");
}

TEST(HostStatusRegister, KeepsTheLinkBitOnly) {
    Script s = powered_on();
    s.write(REG_HOST_STATUS, 0xFFFFFFFF);
    Script all = s;
    s.read(REG_HOST_STATUS, 1);
    passes(s);
    fails(all, all.read(REG_HOST_STATUS, 0xFFFFFFFF), "register contents");
}

TEST(Watchdog, ExpiresExactly100MsAfterTheLastFeed) {
    Script s = powered_on();
    s.move_to(1'000'000);
    s.write(REG_WDOG_FEED, 0);
    Script late = s;
    Script silent = s;
    Script last = s;
    s.move_to(101'000'000);
    s.start(1);
    passes(s);

    late.move_to(101'000'100);
    fails(late, late.start(1), "WDOG_FEED");

    silent.move_to(101'000'000);
    fails(silent, silent.read(REG_HW_ID, 0x4E494331), "WDOG_FEED");

    // An access one step before is in time, and a feed there moves the limit.
    last.move_to(100'999'900);
    last.write(REG_WDOG_FEED, 0);
    last.read(REG_HW_ID, 0x4E494331);
    passes(last);
}

TEST(Watchdog, ACpuStartRestartsIt) {
    Script s = powered_on();
    s.move_to(90'000'000);
    s.start(2);
    s.move_to(189'999'900);
    s.read(REG_HW_ID, 0x4E494331);
    s.start(1);
    passes(s);
}

TEST(Faults, AreNeverLegal) {
    Script s = powered_on();
    fails(s, s.add(Observed::fault, 0x40000200, 1), "address map");
}

TEST(Wait, EndsWithTheFirstBit) {
    Generator g;
    g.clear_start();
    Script s = g.record();
    s.move_to(50'000);
    s.pending(EVENT_MBOX);
    Script late = s;
    s.add(Observed::wait_end);
    s.begin_pass(0x40);
    s.clear(EVENT_MBOX);
    s.read(REG_MB_STATE, 0);
    s.end_pass();
    s.close();
    expect_pass(s);

    late.move_to(50'100);
    const std::uint64_t bad = late.add(Observed::wait_end);
    late.close();
    expect_fail(late, CheckId::registers, "loop", bad);
}

TEST(Wait, DoesNotEndByItself) {
    Generator g;
    g.clear_start();
    Script s = g.record();
    s.move_to(50'000);
    s.add(Observed::wait_end);
    Script closed = s;
    const std::uint64_t bad = s.add(Observed::pass_begin);
    s.time();
    s.read(REG_EV_PENDING, 0);
    s.end_pass();
    s.add(Observed::wait_begin);
    s.close();
    expect_fail(s, CheckId::registers, "loop", bad);

    // The end of the run may end the wait.
    closed.close();
    expect_pass(closed);
}

}  // namespace
