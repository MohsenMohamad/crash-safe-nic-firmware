#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <vector>

#include "generator.hpp"
#include "host/checks/check.hpp"
#include "host/checks/pass_view.hpp"
#include "host/checks/spec.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "script.hpp"
#include "steps.hpp"

// CHK-LOOP: which event a pass serves, and what its handler and the sweep read.
namespace {

namespace spec = nic::checks::spec;
using nic::Observed;
using nic::checks::CheckId;
using script::arm_and_end;
using script::at_the_sweep;
using script::clear;
using script::expect_fail;
using script::expect_pass;
using script::finish_handler;
using script::Generator;
using script::levels_of;
using script::Read;
using script::Script;
using script::sweep_levels;
using script::trace_event;
using script::woken_by;

void fails(Script& s, std::string_view rule, std::uint64_t entry) {
    s.close();
    expect_fail(s, CheckId::loop, rule, entry);
}

void passes(Script& s) {
    s.close();
    expect_pass(s);
}

constexpr std::array<std::uint32_t, 7> kWithLevel = {
    EVENT_FATAL, EVENT_HOST, EVENT_QUEUE, EVENT_CTRL, EVENT_TABLE, EVENT_MBOX, EVENT_LINK};

/// Independent of the implementation: the words of LOP-01 and LOP-02 as a search.
std::uint32_t by_the_rule(std::uint32_t pending, std::uint64_t run, std::uint32_t rotated) {
    const bool rotating = run % spec::rotating_every() == 0;
    for (std::uint32_t step = 1; step <= 8; ++step) {
        const std::uint32_t event = rotating ? (rotated + step) % 8 : step - 1;
        if ((pending >> event) % 2 == 1) {
            return event;
        }
    }
    return 8;
}

TEST(Selection, EveryInput) {
    for (std::uint32_t pending = 1; pending < 256; ++pending) {
        for (std::uint64_t run = 1; run <= 32; ++run) {
            for (std::uint32_t rotated = 0; rotated < 8; ++rotated) {
                ASSERT_EQ(nic::checks::event_to_serve(pending, run, rotated),
                          by_the_rule(pending, run, rotated))
                    << pending << " " << run << " " << rotated;
            }
        }
    }
}

TEST(Selection, LiteralValues) {
    using nic::checks::event_to_serve;
    const std::uint64_t every = spec::rotating_every();
    EXPECT_EQ(event_to_serve(0xFF, every - 1, EVENT_FATAL), EVENT_FATAL);
    EXPECT_EQ(event_to_serve(0xFF, every, EVENT_LINK), EVENT_FATAL);
    EXPECT_EQ(event_to_serve(0xFF, every + 1, EVENT_FATAL), EVENT_FATAL);
    EXPECT_EQ(event_to_serve(0xFF, 2 * every, EVENT_FATAL), EVENT_HOST);
    EXPECT_EQ(event_to_serve(0x84, every, EVENT_LINK), EVENT_QUEUE);
    EXPECT_EQ(event_to_serve(0x84, 2 * every, EVENT_QUEUE), EVENT_LINK);
    EXPECT_EQ(event_to_serve(0x84, 3 * every, EVENT_LINK), EVENT_QUEUE);
    EXPECT_EQ(event_to_serve(0x01, every, EVENT_FATAL), EVENT_FATAL);
    // Run 4 tells the two rules apart.
    EXPECT_EQ(event_to_serve(0xFF, 4, EVENT_FATAL), every == 4 ? EVENT_HOST : EVENT_FATAL);
}

TEST(Loop, EachHandler) {
    for (const std::uint32_t event : kWithLevel) {
        Script s = woken_by({event});
        script::serve(s, event);
        s.begin_pass(0);
        s.end_pass();
        s.add(Observed::wait_begin);
        passes(s);
    }
}

TEST(Loop, AnEventOfLowerPriorityIsServed) {
    Script s = woken_by({EVENT_HOST, EVENT_LINK});
    const std::uint64_t bad = s.clear(EVENT_LINK);
    fails(s, "LOP-01", bad);
}

/// F-73 is this in run 5 of every start.
TEST(Loop, TimerBeforeTable) {
    Script s = woken_by({EVENT_TABLE, EVENT_TIMER});
    const std::uint64_t bad = s.clear(EVENT_TIMER);
    fails(s, "LOP-01", bad);
}

/// The rotating run with this number behind run 8: 12 and 16, or 16 and 32.
std::uint32_t rotating_run(std::uint32_t number) {
    const auto every = static_cast<std::uint32_t>(spec::rotating_every());
    return ((8 / every) + number) * every;
}

/// Keeps the given events pending from run 8 on, until run `last` is over.
Generator kept_pending(const std::vector<std::uint32_t>& events, std::uint32_t passes) {
    Generator g;
    bool on = false;
    g.after_clear = [&g, &on, events](std::uint32_t served) {
        on = on || served == EVENT_LINK;
        for (const std::uint32_t event : events) {
            if (on) {
                event == EVENT_QUEUE ? g.raise_queue(0) : g.raise(event);
            }
        }
    };
    g.start(0);
    for (std::uint32_t i = 0; i < passes; ++i) {
        g.pass();
    }
    g.after_clear = nullptr;
    return g;
}

TEST(Loop, RotatingRuns) {
    // The next run is rotating.
    const Generator g = kept_pending({EVENT_QUEUE, EVENT_TIMER, EVENT_MBOX}, rotating_run(1) - 1);
    Script right = Generator{g}.record();
    right.begin_pass(0x64);
    clear(right, EVENT_QUEUE);
    right.read(0x200, 0);
    right.read(0x208, 0);
    right.end_pass();
    passes(right);

    for (const std::uint32_t wrong : {EVENT_TIMER, EVENT_MBOX}) {
        Script s = Generator{g}.record();
        s.begin_pass(0x64);
        const std::uint64_t bad = s.clear(wrong);
        fails(s, "LOP-02", bad);
    }
}

TEST(Loop, TheSecondRotatingRunGoesOnBehindTheFirst) {
    Script s = kept_pending({EVENT_QUEUE, EVENT_TIMER, EVENT_MBOX}, rotating_run(2) - 1).record();
    s.begin_pass(0x64);
    s.read(REG_QUEUE_PENDING, 1);
    const std::uint64_t bad = s.write(REG_QUEUE_PENDING, 1);
    fails(s, "LOP-02", bad);
}

/// Behind LINK comes FATAL. F-98 serves LINK there.
TEST(Loop, ARotatingRunGoesOnWithFatalBehindLink) {
    Script s = kept_pending({EVENT_FATAL, EVENT_LINK}, rotating_run(1) - 1).record();
    s.begin_pass(0x81);
    const std::uint64_t bad = s.clear(EVENT_LINK);
    fails(s, "LOP-02", bad);
}

/// The first rotating run goes on behind LINK too, so run 4 serves what comes first.
TEST(Loop, TheFirstRotatingRunBeginsWithFatal) {
    Generator g;
    g.start(0);
    for (int run = 1; run <= 3; ++run) {
        g.pass();
    }
    Script& s = g.record();
    s.begin_pass(0xD8);
    const std::uint64_t bad = s.clear(EVENT_LINK);
    fails(s, spec::rotating_every() == 4 ? "LOP-02" : "LOP-01", bad);
}

/// Each rule rejects a firmware that follows the other one: all eight events are pending
/// in run 8, and by the rule of 4 it serves HOST.
TEST(Loop, TheOtherRuleFails) {
    Generator g;
    g.after_clear = [&g](std::uint32_t served) {
        served == EVENT_QUEUE ? g.raise_queue(0) : g.raise(served);
    };
    g.start(0);
    for (int run = 1; run <= 7; ++run) {
        g.pass();
    }
    g.after_clear = nullptr;
    const bool fourth = spec::rotating_every() == 4;
    Script s = g.record();
    s.begin_pass(0xDF);
    const std::uint64_t bad = s.clear(fourth ? EVENT_FATAL : EVENT_HOST);
    fails(s, fourth ? "LOP-02" : "LOP-01", bad);
    g.pass();
    passes(g.record());
}

/// Idle passes do not count. With them, the rotating run would come earlier.
TEST(Loop, IdlePassesDoNotCount) {
    Generator g;
    g.clear_start();
    // Each of these runs has an idle pass behind it.
    for (std::uint32_t run = 9; run < rotating_run(1); ++run) {
        g.raise(EVENT_MBOX);
        g.settle();
    }
    g.raise(EVENT_FATAL);
    g.raise(EVENT_LINK);
    Script rotating = g.record();
    g.settle();  // FATAL, then LINK
    g.record().close();
    expect_pass(g.record());

    rotating.wake(0x81);
    const std::uint64_t bad = rotating.clear(EVENT_LINK);
    fails(rotating, "LOP-02", bad);
}

TEST(Loop, AnEventThatIsNotPending) {
    Script s = woken_by({EVENT_HOST});
    const std::uint64_t bad = s.clear(EVENT_FATAL);
    fails(s, "LOP-01", bad);

    // With nothing pending at all.
    Script idle = woken_by({EVENT_MBOX});
    clear(idle, EVENT_MBOX);
    idle.read(REG_MB_STATE, 0);
    idle.end_pass();
    idle.begin_pass(0);
    const std::uint64_t none = idle.clear(EVENT_MBOX);
    fails(idle, "LOP-01", none);
}

TEST(Loop, AnIdlePassAlthoughAnEventIsPending) {
    Script fed = woken_by({EVENT_MBOX});
    const std::uint64_t bad = fed.feed();
    fed.add(Observed::pass_end);
    fails(fed, "LOP-01", bad);

    // After the start the software-pending bits count as well: TIMER has no bit in
    // EV_PENDING there.
    Generator g;
    g.start(0);
    for (int run = 1; run <= 5; ++run) {
        g.pass();
    }
    Script& s = g.record();
    s.begin_pass(0xC0);
    const std::uint64_t skipped = s.clear(EVENT_MBOX);
    fails(s, "LOP-01", skipped);
}

TEST(Loop, TwoEventsInOnePass) {
    Script at_once = woken_by({EVENT_CTRL, EVENT_MBOX});
    const std::uint64_t both = at_once.write(REG_EV_PENDING, 0x48);
    fails(at_once, "loop", both);

    Script in_turn = woken_by({EVENT_CTRL, EVENT_MBOX});
    in_turn.clear(EVENT_CTRL);
    in_turn.read(REG_CC_STATE, 0);
    in_turn.read(REG_CC_SEQ, 0);
    const std::uint64_t second = in_turn.clear(EVENT_MBOX);
    fails(in_turn, "loop", second);

    Script then_queue = woken_by({EVENT_HOST, EVENT_QUEUE});
    then_queue.clear(EVENT_HOST);
    then_queue.read(REG_HOST_STATE, 0);
    then_queue.read(REG_QUEUE_PENDING, 1);
    const std::uint64_t queue = then_queue.write(REG_QUEUE_PENDING, 1);
    fails(then_queue, "loop", queue);
}

/// The other bits of the write are reserved, and bit 2 is read-only.
TEST(Loop, HarmlessBitsInTheClear) {
    Script s = woken_by({EVENT_MBOX});
    s.write(REG_EV_PENDING, 0xFFFFFF44);
    s.read(REG_MB_STATE, 0);
    s.end_pass();
    passes(s);
}

TEST(Loop, AWriteBeforeTheClear) {
    Script s = woken_by({EVENT_LINK});
    const std::uint64_t bad = s.write(REG_HOST_STATUS, 1);
    s.close();
    // CHK-HOST sees the same write, because LINK_STATE was not read. So the check is
    // looked at alone.
    nic::checks::Suite suite{nic::Profile::primary, {}};
    for (const auto& entry : s.entries()) {
        suite.observe(entry);
    }
    ASSERT_TRUE(suite.loop().violation());
    EXPECT_EQ(suite.loop().violation()->entry, bad);
    EXPECT_EQ(suite.loop().violation()->field, "first write of a pass");
}

TEST(Loop, EvPendingIsNotRead) {
    Generator g;
    g.clear_start();
    g.raise(EVENT_MBOX);
    Script s = g.record();
    s.add(Observed::wait_end);
    s.add(Observed::pass_begin);
    s.time();
    Script idle = s;
    const std::uint64_t bad = s.clear(EVENT_MBOX);
    fails(s, "loop", bad);

    const std::uint64_t fed = idle.feed();
    idle.add(Observed::pass_end);
    fails(idle, "loop", fed);
}

/// F-11 and its relatives. A read of another level before the clear is legal.
TEST(Loop, TheLevelIsReadBeforeTheClear) {
    for (const std::uint32_t event : kWithLevel) {
        for (const Read& early : levels_of(event)) {
            Script s = woken_by({event});
            s.read(early.offset, early.value);
            const std::uint64_t bad = clear(s, event);
            for (const Read& level : levels_of(event)) {
                s.read(level.offset, level.value);
            }
            finish_handler(s, event);
            fails(s, "DEV-05", bad);
        }
        Script other = woken_by({event});
        other.read(event == EVENT_MBOX ? REG_HOST_STATE : REG_MB_STATE, 0);
        other.read(0x248, 0);  // Q_HOST of queue 1, which is not served
        clear(other, event);
        for (const Read& level : levels_of(event)) {
            other.read(level.offset, level.value);
        }
        finish_handler(other, event);
        passes(other);
    }
}

TEST(Loop, ALevelIsNotRead) {
    for (const std::uint32_t event : kWithLevel) {
        for (const Read& missing : levels_of(event)) {
            if (event == EVENT_LINK && missing.offset == REG_LINK_STATE) {
                continue;  // CHK-TRACE and CHK-HOST need the value. See the next test.
            }
            Script s = woken_by({event});
            clear(s, event);
            for (const Read& level : levels_of(event)) {
                if (level.offset != missing.offset) {
                    s.read(level.offset, level.value);
                }
            }
            finish_handler(s, event);
            fails(s, "DEV-05", s.next_number() - 1);
        }
    }
}

/// The spec says which queues: those that were read as pending.
TEST(Loop, ServedQueues) {
    Generator g;
    g.clear_start();
    g.raise_queue(1);
    g.raise_queue(8);
    Script s = g.record();
    s.wake(0x04);
    s.read(REG_QUEUE_PENDING, 0x102);
    Script one = s;
    Script all = s;
    s.write(REG_QUEUE_PENDING, 0x102);
    s.read(0x240, 0);
    s.read(0x248, 0);
    s.read(0x400, 0);
    Script missing = s;
    s.read(0x408, 0);
    s.end_pass();
    passes(s);

    const std::uint64_t only_one = one.write(REG_QUEUE_PENDING, 0x002);
    fails(one, "loop", only_one);
    const std::uint64_t too_many = all.write(REG_QUEUE_PENDING, 0x1FF);
    fails(all, "loop", too_many);
    const std::uint64_t end = missing.end_pass();
    fails(missing, "DEV-05", end);
}

TEST(Loop, AllQueuesIfSoftwarePending) {
    // Run 3 after a start. The hardware bits are all set as well, so a queue has to
    // be cleared before to tell the two apart: a restart between clear and handler
    // does not help, because it sets them again. The sweep does, see below.
    Generator g;
    g.clear_start();
    g.lose_next(EVENT_QUEUE);
    g.enable(3, true);
    g.run_until(9'000'000);
    g.raise_queue(0);
    g.settle();
    g.run_until(10'000'100);  // the sweep pass is over
    Script s = g.record();
    s.begin_pass(0x00);
    s.read(REG_QUEUE_PENDING, 0);
    const std::uint64_t bad = s.write(REG_QUEUE_PENDING, 0x008);
    fails(s, "loop", bad);
}

TEST(Loop, QueuePendingIsNotRead) {
    Script s = woken_by({EVENT_QUEUE});
    const std::uint64_t bad = s.write(REG_QUEUE_PENDING, 1);
    fails(s, "loop", bad);
}

/// LOP-04: 256 accesses in the whole pass are legal, the 257th is not.
TEST(Loop, AccessesOfAPass) {
    for (const std::uint32_t accesses : {256U, 257U}) {
        Script s = woken_by({EVENT_MBOX});
        s.clear(EVENT_MBOX);
        // TIME_US, EV_PENDING, the clear, and the feed are four more.
        for (std::uint32_t i = 4; i < accesses; ++i) {
            s.read(REG_MB_STATE, 0);
        }
        const std::uint64_t last = s.feed();
        s.add(Observed::pass_end);
        if (accesses == 256) {
            passes(s);
        } else {
            fails(s, "LOP-04", last);
        }
    }
}

/// Later stages answer the two bad requests of the rows in the pass that reads them.
/// The answer empties the slot, and one more pass may follow (DEV-04).
TEST(Loop, AnAnswerInThePass) {
    struct Case {
        std::uint32_t event;
        std::uint32_t state;
        std::uint32_t full;
        std::uint32_t done;
        std::uint32_t answer;
    };
    static constexpr auto kCases = std::to_array<Case>({{.event = EVENT_CTRL,
                                                         .state = REG_CC_STATE,
                                                         .full = 0x00020001,
                                                         .done = REG_CC_DONE,
                                                         .answer = 0x00010001},
                                                        {.event = EVENT_MBOX,
                                                         .state = REG_MB_STATE,
                                                         .full = 0x00140001,
                                                         .done = REG_MB_DONE,
                                                         .answer = 1}});
    for (const Case& row : kCases) {
        const auto serve_slot = [&](Script& s, std::uint32_t state) {
            s.clear(row.event);
            s.read(row.state, state);
            if (row.event == EVENT_CTRL) {
                s.read(REG_CC_SEQ, 1);
            }
        };
        for (const bool sets : {false, true}) {
            Generator g;
            g.clear_start();
            g.change(row.event);
            Script s = g.record();
            s.wake(spec::bit(row.event));
            serve_slot(s, row.full);
            s.write(row.done, row.answer);
            if (sets) {
                s.at_last_access()->pending(row.event);
            }
            s.end_pass();
            if (sets) {
                s.begin_pass(spec::bit(row.event));
                serve_slot(s, 0);
                s.end_pass();
            }
            s.begin_pass(0);
            s.end_pass();
            s.add(Observed::wait_begin);
            passes(s);
        }
    }
}

TEST(Loop, TheMarksOfAWait) {
    Script s = woken_by({EVENT_MBOX});
    s.clear(EVENT_MBOX);
    s.read(REG_MB_STATE, 0);
    s.end_pass();
    const std::uint64_t bad = s.add(Observed::wait_begin);
    fails(s, "loop", bad);

    Generator g;
    g.start(0);
    while (!g.waiting()) {
        g.pass();
    }
    Script busy = g.record();
    busy.entries().pop_back();  // the wait_begin
    const std::uint64_t next = busy.next_number();
    busy.begin_pass(0);
    busy.end_pass();
    fails(busy, "loop", next);
}

/// A bit that is set in the idle pass ends the wait at once, with or without marks.
TEST(Loop, AWaitThatEndsAtOnce) {
    for (const bool marks : {false, true}) {
        Script s = woken_by({EVENT_MBOX});
        s.clear(EVENT_MBOX);
        s.read(REG_MB_STATE, 0);
        s.end_pass();
        s.begin_pass(0);
        s.at_last_access()->pending(EVENT_MBOX);
        s.end_pass();
        if (marks) {
            s.add(Observed::wait_begin);
            s.add(Observed::wait_end);
        }
        s.begin_pass(0x40);
        s.clear(EVENT_MBOX);
        s.read(REG_MB_STATE, 0);
        s.end_pass();
        passes(s);
    }
}

/// Run 9 serves FATAL with ERR_STICKY = 3.
Script misuse() {
    Generator g;
    g.clear_start();
    Script s = g.record();
    s.level(REG_ERR_STICKY, 3);
    s.pending(EVENT_FATAL);
    s.wake(0x01);
    s.clear(EVENT_FATAL);
    s.read(REG_ERR_STICKY, 3);
    return s;
}

TEST(Misuse, TheBitsReadAreWrittenBack) {
    Script missing = misuse();
    trace_event(missing, EVENT_FATAL);
    const std::uint64_t end = missing.end_pass();
    fails(missing, "FATAL handler", end);

    Script partly = misuse();
    partly.write(REG_ERR_STICKY, 1);
    trace_event(partly, EVENT_FATAL);
    const std::uint64_t part_end = partly.end_pass();
    fails(partly, "FATAL handler", part_end);

    // A bit that comes after the read must stay.
    Script unread = misuse();
    const std::uint64_t bad = unread.write(REG_ERR_STICKY, 0x1F);
    fails(unread, "FATAL handler", bad);
}

TEST(Misuse, OnlyTheFatalHandlerClearsIt) {
    Script s = woken_by({EVENT_HOST});
    s.clear(EVENT_HOST);
    s.read(REG_HOST_STATE, 0);
    s.read(REG_ERR_STICKY, 0);
    const std::uint64_t bad = s.write(REG_ERR_STICKY, 1);
    fails(s, "FATAL handler", bad);
}

/// After the write-back an early sweep follows: TIMER is software-pending.
TEST(Misuse, RequestsAnEarlySweep) {
    Generator g;
    g.clear_start();
    g.change(EVENT_FATAL);
    g.pass();
    Script none = g.record();
    Script empty = g.record();
    g.settle();
    g.run_until(25'000'000);
    g.record().close();
    expect_pass(g.record());

    none.begin_pass(0);
    const std::uint64_t idle = none.feed();
    none.add(Observed::pass_end);
    fails(none, "LOP-01", idle);

    empty.begin_pass(0);
    empty.clear(EVENT_TIMER);
    empty.write(REG_TIMER_CMP, 10'000);
    empty.write(REG_TIMER_ON, 1);
    const std::uint64_t end = empty.end_pass();
    fails(empty, "LOP-05", end);
}

TEST(Sweep, EveryLevelIsRead) {
    const auto quiet = [](Generator&) {};
    Script s = at_the_sweep(quiet);
    for (const Read& level : sweep_levels()) {
        s.read(level.offset, level.value);
    }
    // No level differs, so no pending bit has to be read.
    arm_and_end(s);
    passes(s);

    for (const Read& missing : sweep_levels()) {
        Script incomplete = at_the_sweep(quiet);
        for (const Read& level : sweep_levels()) {
            if (level.offset != missing.offset) {
                incomplete.read(level.offset, level.value);
            }
        }
        const std::uint64_t end = arm_and_end(incomplete);
        fails(incomplete, "LOP-05", end);
    }
}

/// The link is down and the event was lost. The sweep has read everything else.
Script lost_link() {
    Script s = at_the_sweep([](Generator& g) {
        g.lose_next(EVENT_LINK);
        g.change_link(false);
    });
    for (const Read& level : sweep_levels()) {
        if (level.offset != REG_LINK_STATE) {
            s.read(level.offset, level.value);
        }
    }
    return s;
}

TEST(Sweep, ALostEventIsServedByTheNextPass) {
    Script s = lost_link();
    s.read(REG_LINK_STATE, 0);
    s.read(REG_EV_PENDING, 0);
    arm_and_end(s);
    Script ignored = s;
    s.begin_pass(0);
    s.clear(EVENT_LINK);
    s.read(REG_LINK_STATE, 0);
    s.read(REG_LINK_RATE, 10'000'000);
    s.write(REG_HOST_STATUS, 0);
    trace_event(s, EVENT_LINK);
    s.end_pass();
    passes(s);

    ignored.begin_pass(0);
    const std::uint64_t idle = ignored.feed();
    ignored.add(Observed::pass_end);
    fails(ignored, "LOP-01", idle);
}

/// F-45: the pending bit is read before the level.
TEST(Sweep, ThePendingBitIsReadBeforeTheLevel) {
    Script s = lost_link();
    s.read(REG_EV_PENDING, 0);
    s.read(REG_LINK_STATE, 0);
    const std::uint64_t end = arm_and_end(s);
    fails(s, "LOP-05", end);
}

/// F-45 with one read of QUEUE_PENDING for each queue. The read for queue 4 comes
/// after the level of queue 3 and shows its bit. So nothing was lost, and the next
/// pass serves queue 3 only.
TEST(Sweep, AFalseLossOfAQueue) {
    Script s = at_the_sweep([](Generator&) {});
    for (const Read& level : sweep_levels()) {
        if (level.offset < 0x200) {
            s.read(level.offset, level.value);
        }
    }
    for (std::uint32_t queue = 0; queue < 9; ++queue) {
        s.read(REG_QUEUE_PENDING, queue <= 3 ? 0 : 0x008);
        s.read(0x200 + (queue * 0x40), 0);
        if (queue == 3) {
            s.level(0x2C8, 1);
            s.pending_queue(3);
        }
        s.read(0x208 + (queue * 0x40), queue == 3 ? 1 : 0);
    }
    arm_and_end(s);
    s.begin_pass(0x04);
    s.read(REG_QUEUE_PENDING, 0x008);
    Script right = s;
    const std::uint64_t bad = s.write(REG_QUEUE_PENDING, 0x1FF);
    fails(s, "loop", bad);

    right.write(REG_QUEUE_PENDING, 0x008);
    right.read(0x2C0, 0);
    right.read(0x2C8, 1);
    right.end_pass();
    passes(right);
}

/// A second queue is pending when the sweep comes. Its bit in EV_PENDING must not hide
/// the loss on queue 1.
TEST(Sweep, APendingQueueDoesNotHideALostOne) {
    Script s = at_the_sweep([](Generator& g) {
        g.lose_next(EVENT_QUEUE);
        g.enable(1, true);
    });
    s.at_last_access()->pending_queue(0);
    for (const Read& level : sweep_levels()) {
        s.read(level.offset, level.offset == 0x248 ? 1 : level.value);
    }
    s.read(REG_QUEUE_PENDING, 0x001);
    arm_and_end(s);
    s.begin_pass(0x04);
    s.read(REG_QUEUE_PENDING, 0x001);
    Script hidden = s;
    s.write(REG_QUEUE_PENDING, 0x1FF);
    for (std::uint32_t queue = 0; queue < 9; ++queue) {
        s.read(0x200 + (queue * 0x40), 0);
        s.read(0x208 + (queue * 0x40), queue == 1 ? 1 : 0);
    }
    s.end_pass();
    passes(s);

    const std::uint64_t bad = hidden.write(REG_QUEUE_PENDING, 0x001);
    fails(hidden, "loop", bad);
}

/// The level changes and sets its bit between the two reads of a legal sweep. Then
/// nothing is lost, and the hardware bit serves it.
TEST(Sweep, AChangeInsideTheSweepIsNotALoss) {
    Script s = at_the_sweep([](Generator&) {});
    for (const Read& level : sweep_levels()) {
        if (level.offset == REG_HOST_STATE) {
            s.level(REG_HOST_STATE, 2);
            s.pending(EVENT_HOST);
            s.read(REG_HOST_STATE, 2);
        } else {
            s.read(level.offset, level.value);
        }
    }
    s.read(REG_EV_PENDING, 0x02);
    arm_and_end(s);
    s.begin_pass(0x02);
    s.clear(EVENT_HOST);
    s.read(REG_HOST_STATE, 2);
    trace_event(s, EVENT_HOST);
    s.end_pass();
    s.begin_pass(0);
    s.end_pass();
    s.add(Observed::wait_begin);
    passes(s);
}

/// The record cannot tell which of two reads the firmware compared. Both results are
/// accepted.
TEST(Sweep, TwoReadsOfALevelThatChangesInBetween) {
    for (const bool found : {false, true}) {
        Script s = lost_link();
        // The lost change is taken back and comes again, both unseen by the events.
        s.level(REG_LINK_STATE, 1);
        s.add(Observed::lost, spec::reg(REG_EV_PENDING), 0x80);
        s.read(REG_LINK_STATE, 1);
        s.level(REG_LINK_STATE, 0);
        s.add(Observed::lost, spec::reg(REG_EV_PENDING), 0x80);
        s.read(REG_LINK_STATE, 0);
        s.read(REG_EV_PENDING, 0);
        arm_and_end(s);
        s.begin_pass(0);
        if (found) {
            s.clear(EVENT_LINK);
            s.read(REG_LINK_STATE, 0);
            s.read(REG_LINK_RATE, 10'000'000);
            s.write(REG_HOST_STATUS, 0);
            trace_event(s, EVENT_LINK);
            s.end_pass();
        } else {
            s.end_pass();
            s.add(Observed::wait_begin);
        }
        passes(s);
    }
}

/// Reads by another handler do not count as a service (docs/spec/firmware.md, Sweep).
TEST(Sweep, AReadByAnotherHandlerIsNoService) {
    Generator g;
    g.clear_start();
    g.lose_next(EVENT_HOST);
    g.change(EVENT_HOST);
    g.raise(EVENT_MBOX);
    Script s = g.record();
    s.wake(0x40);
    s.clear(EVENT_MBOX);
    s.read(REG_MB_STATE, 0);
    s.read(REG_HOST_STATE, 2);
    s.end_pass();
    s.begin_pass(0);
    s.end_pass();
    s.add(Observed::wait_begin);
    s.move_to(10'000'000);
    s.level(REG_TIMER_ON, 0);
    s.pending(EVENT_TIMER);
    s.wake(0x20);
    s.clear(EVENT_TIMER);
    for (const Read& level : sweep_levels()) {
        s.read(level.offset, level.offset == REG_HOST_STATE ? 2 : level.value);
    }
    s.read(REG_EV_PENDING, 0);
    arm_and_end(s);
    s.begin_pass(0);
    const std::uint64_t bad = s.feed();
    s.add(Observed::pass_end);
    fails(s, "LOP-01", bad);
}

}  // namespace
