// The machine: order around an access, passes, waits, and a CPU restart from
// every place where one can happen.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <iterator>
#include <memory>
#include <utility>
#include <vector>

#include "interface/registers.h"
#include "interface/settings.h"
#include "interface/testbench.hpp"
#include "model/tests/frames.hpp"
#include "model/tests/recording.hpp"
#include "model/tests/stand_in.h"

namespace nic {
namespace {

constexpr std::uint64_t kPeriod = 100'000'000;

/// Calls the test around every access.
class Hooks final : public Scheduler {
  public:
    using Hook = std::function<void(const Access&, Stimulus&)>;

    void before(const Access& access, Stimulus& stimulus) noexcept override {
        ++before_calls;
        if (on_before) {
            on_before(access, stimulus);
        }
    }
    void after(const Access& access, Stimulus& stimulus) noexcept override {
        ++after_calls;
        if (on_after) {
            on_after(access, stimulus);
        }
    }

    void reset() {
        on_before = nullptr;
        on_after = nullptr;
        before_calls = 0;
        after_calls = 0;
    }

    Hook on_before;
    Hook on_after;
    int before_calls = 0;
    int after_calls = 0;
};

stand_in_step reads(std::uint32_t offset) {
    return {.address = at(offset), .value = 0, .write = false};
}
stand_in_step writes(std::uint32_t offset, std::uint32_t value) {
    return {.address = at(offset), .value = value, .write = true};
}

class MachineTest : public testing::Test {
  public:
    /// The start sequence clears both pending registers unless the test gives
    /// another one. It then ends at 200 ns.
    void power_on(std::vector<stand_in_step> pass, bool handled = false,
                  const PowerOn& options = {}) {
        power_on_with({writes(REG_EV_PENDING, 0xFF), writes(REG_QUEUE_PENDING, 0x1F)},
                      std::move(pass), handled, options);
    }

    void power_on_with(std::vector<stand_in_step> start, std::vector<stand_in_step> pass,
                       bool handled, const PowerOn& options = {}) {
        start_ = std::move(start);
        pass_ = std::move(pass);
        play(handled);
        machine_ = make_machine(Profile::small, options, recording_, hooks_);
        EXPECT_EQ(recording_.take(), Entries{cpu_start(0, 0)});
    }

    void play(bool handled) {
        stand_in_play({.steps = start_.data(), .count = start_.size(), .handled = false},
                      {.steps = pass_.data(), .count = pass_.size(), .handled = handled});
    }

    /// Runs the start sequence and one idle pass of one read, up to the wait at 300 ns.
    void run_into_the_wait() {
        power_on({reads(REG_EV_PENDING)});
        machine_->run_pass();
        machine_->run_pass();
        EXPECT_EQ(
            recording_.take(),
            (Entries{write(0, at(REG_EV_PENDING), 0xFF), write(100, at(REG_QUEUE_PENDING), 0x1F),
                     mark(200, Observed::pass_begin), read(200, at(REG_EV_PENDING), 0),
                     mark(300, Observed::pass_end), mark(300, Observed::wait_begin)}));
    }

    Recording recording_;
    Hooks hooks_;
    std::vector<stand_in_step> start_;
    std::vector<stand_in_step> pass_;
    std::unique_ptr<Machine> machine_;
};

TEST_F(MachineTest, StartSequenceThenPasses) {
    power_on({reads(REG_BOOT_COUNT), writes(REG_FW_STATE, 1)}, true);
    machine_->run_pass();
    EXPECT_EQ(recording_.take(), (Entries{write(0, at(REG_EV_PENDING), 0xFF),
                                          write(100, at(REG_QUEUE_PENDING), 0x1F)}));
    machine_->run_pass();
    machine_->run_pass();
    EXPECT_EQ(recording_.take(),
              (Entries{mark(200, Observed::pass_begin), read(200, at(REG_BOOT_COUNT), 1),
                       write(300, at(REG_FW_STATE), 1), mark(400, Observed::pass_end),
                       mark(400, Observed::pass_begin), read(400, at(REG_BOOT_COUNT), 1),
                       write(500, at(REG_FW_STATE), 1), mark(600, Observed::pass_end)}));
    EXPECT_EQ(stand_in_seen().last_read, 1);
    machine_->close();
    EXPECT_EQ(recording_.take(), Entries{mark(600, Observed::closed)});
}

TEST_F(MachineTest, EveryStartFindsThePattern) {
    PowerOn options;
    options.state_fill = 0x3C;
    power_on({}, true, options);
    for (std::uint32_t start = 1; start <= 3; ++start) {
        machine_->run_pass();
        EXPECT_EQ(stand_in_seen().starts, start);
        EXPECT_EQ(stand_in_seen().first_byte, 0x3C);
        EXPECT_EQ(stand_in_seen().last_byte, 0x3C);
        machine_->restart_cpu(2);
    }
}

TEST_F(MachineTest, NextDueTime) {
    power_on({reads(REG_EV_PENDING)});
    EXPECT_EQ(machine_->next_due_ns(), 0);  // The start sequence.
    machine_->run_pass();
    EXPECT_EQ(machine_->next_due_ns(), 200);  // The first pass.
    machine_->run_pass();
    EXPECT_EQ(machine_->next_due_ns(), kPeriod);  // The CPU waits, and only the watchdog runs.
    static_cast<void>(machine_->receive(Frame(60), 5'000, 0));
    EXPECT_EQ(machine_->next_due_ns(), 5'000);
    machine_->run_until(5'000);
    EXPECT_EQ(machine_->next_due_ns(), 5'000);  // Due, and not applied yet.
    machine_->run_until(5'001);
    EXPECT_EQ(machine_->next_due_ns(), kPeriod);
    machine_->raise_event(EVENT_LINK);
    EXPECT_EQ(machine_->next_due_ns(), 5'001);  // A pass.
}

TEST_F(MachineTest, NextPassIsDueAtOnce) {
    power_on({reads(REG_EV_PENDING)}, true);
    machine_->run_pass();
    machine_->run_pass();
    EXPECT_EQ(machine_->next_due_ns(), 300);
}

TEST_F(MachineTest, WaitEndsWithAnEvent) {
    run_into_the_wait();
    machine_->run_until(1'050);
    EXPECT_EQ(machine_->now_ns(), 1'050);
    EXPECT_EQ(recording_.take(), Entries{});
    machine_->set_link(false, 0);
    machine_->run_pass();
    EXPECT_EQ(recording_.take(),
              (Entries{level(1'050, at(REG_LINK_STATE), 0), event(1'050, EVENT_LINK),
                       mark(1'050, Observed::wait_end), mark(1'050, Observed::pass_begin),
                       read(1'050, at(REG_EV_PENDING), bit(EVENT_LINK)),
                       mark(1'150, Observed::pass_end), mark(1'150, Observed::wait_begin)}));
    // The bit is still set, so the next wait takes no time.
    machine_->run_pass();
    EXPECT_EQ(recording_.take(),
              (Entries{mark(1'150, Observed::wait_end), mark(1'150, Observed::pass_begin),
                       read(1'150, at(REG_EV_PENDING), bit(EVENT_LINK)),
                       mark(1'250, Observed::pass_end), mark(1'250, Observed::wait_begin)}));
}

TEST_F(MachineTest, TimerEndsTheWait) {
    power_on_with({writes(REG_EV_PENDING, 0xFF), writes(REG_QUEUE_PENDING, 0x1F),
                   writes(REG_TIMER_CMP, 7), writes(REG_TIMER_ON, 1)},
                  {writes(REG_EV_PENDING, bit(EVENT_TIMER))}, false);
    machine_->run_pass();
    machine_->run_pass();
    static_cast<void>(recording_.take());

    // Stopped exactly when the timer is due: the host still comes first.
    machine_->run_until(7'000);
    EXPECT_EQ(recording_.take(), Entries{});
    machine_->raise_event(EVENT_MBOX);
    machine_->run_pass();
    EXPECT_EQ(recording_.take(),
              (Entries{event(7'000, EVENT_MBOX), level(7'000, at(REG_TIMER_ON), 0),
                       event(7'000, EVENT_TIMER), mark(7'000, Observed::wait_end),
                       mark(7'000, Observed::pass_begin),
                       write(7'000, at(REG_EV_PENDING), bit(EVENT_TIMER)),
                       mark(7'100, Observed::pass_end), mark(7'100, Observed::wait_begin)}));
}

TEST_F(MachineTest, RunUntilFinishesTheOpenPass) {
    power_on({reads(REG_BOOT_COUNT), reads(REG_BOOT_COUNT), reads(REG_BOOT_COUNT)}, true);
    machine_->run_until(0);
    EXPECT_EQ(recording_.take(), Entries{});
    machine_->run_until(201);
    EXPECT_EQ(machine_->now_ns(), 500);
    EXPECT_EQ(recording_.take().back(), mark(500, Observed::pass_end));
    machine_->run_until(400);  // Reached already.
    machine_->run_until(500);
    EXPECT_EQ(recording_.take(), Entries{});
}

TEST_F(MachineTest, OrderAroundAnAccess) {
    power_on({reads(REG_LINK_STATE), reads(REG_LINK_STATE)}, true);
    machine_->run_pass();
    static_cast<void>(recording_.take());
    std::vector<std::uint32_t> values;
    hooks_.on_before = [&](const Access& access, Stimulus& stimulus) {
        EXPECT_FALSE(access.write);
        EXPECT_EQ(access.address, at(REG_LINK_STATE));
        if (stimulus.now_ns() == 200) {
            stimulus.set_link(false, 0);
        }
    };
    hooks_.on_after = [&](const Access& access, Stimulus& stimulus) {
        values.push_back(access.value);
        if (stimulus.now_ns() == 200) {
            stimulus.set_link(true, 1'000'000);
        }
    };
    machine_->run_pass();
    EXPECT_EQ(values, (std::vector<std::uint32_t>{0, 1}));
    EXPECT_EQ(recording_.take(),
              (Entries{mark(200, Observed::pass_begin), level(200, at(REG_LINK_STATE), 0),
                       event(200, EVENT_LINK), read(200, at(REG_LINK_STATE), 0),
                       level(200, at(REG_LINK_STATE), 1), event(200, EVENT_LINK),
                       read(300, at(REG_LINK_STATE), 1), mark(400, Observed::pass_end)}));
}

// The timer is due at the time of the read at 1,000 ns: it comes before `before`.
TEST_F(MachineTest, DueEventsComeBeforeTheScheduler) {
    power_on_with({writes(REG_TIMER_CMP, 1), writes(REG_TIMER_ON, 1)},
                  std::vector<stand_in_step>(20, reads(REG_BOOT_COUNT)), true);
    hooks_.on_before = [](const Access& /*access*/, Stimulus& stimulus) {
        if (stimulus.now_ns() == 1'000) {
            stimulus.raise_event(EVENT_MBOX);
        }
    };
    machine_->run_pass();
    machine_->run_pass();
    Entries at_1000 = recording_.take();
    std::erase_if(at_1000, [](const Entry& entry) { return entry.time_ns != 1'000; });
    EXPECT_EQ(at_1000, (Entries{level(1'000, at(REG_TIMER_ON), 0), event(1'000, EVENT_TIMER),
                                event(1'000, EVENT_MBOX), read(1'000, at(REG_BOOT_COUNT), 1)}));
}

// DEV-01: a timer that is reached already fires with the write itself, so what
// `after` does comes later.
TEST_F(MachineTest, LateTimerFiresWithTheWrite) {
    power_on_with({writes(REG_TIMER_ON, 1), writes(REG_TIMER_CMP, 0x80000000),
                   writes(REG_TIMER_ON, 1), writes(REG_TIMER_CMP, 0)},
                  {}, true);
    hooks_.on_after = [&](const Access& /*access*/, Stimulus& stimulus) {
        if (hooks_.after_calls != 3) {
            stimulus.raise_event(EVENT_MBOX);
        }
    };
    machine_->run_pass();
    EXPECT_EQ(
        recording_.take(),
        (Entries{
            write(0, at(REG_TIMER_ON), 1), level(0, at(REG_TIMER_ON), 0), event(0, EVENT_TIMER),
            event(0, EVENT_MBOX), write(100, at(REG_TIMER_CMP), 0x80000000), event(100, EVENT_MBOX),
            write(200, at(REG_TIMER_ON), 1), write(300, at(REG_TIMER_CMP), 0),
            level(300, at(REG_TIMER_ON), 0), event(300, EVENT_TIMER), event(300, EVENT_MBOX)}));
}

// DEV-05: a change right after the clear, at the same time, sets the bit again.
TEST_F(MachineTest, ChangeRightAfterTheClear) {
    power_on({writes(REG_EV_PENDING, 0xFF), reads(REG_EV_PENDING)}, true);
    machine_->run_pass();
    hooks_.on_after = [](const Access& access, Stimulus& stimulus) {
        if (access.write) {
            stimulus.hold_old_generation(true);
        }
    };
    machine_->run_pass();
    EXPECT_EQ(stand_in_seen().last_read, bit(EVENT_TABLE));
}

TEST_F(MachineTest, RestartBeforeAnAccessPreventsIt) {
    power_on({writes(REG_HOST_STATUS, 1), writes(REG_FEAT_OFFER_LOW, 5)}, true);
    machine_->run_pass();
    static_cast<void>(recording_.take());
    hooks_.reset();
    hooks_.on_before = [](const Access& access, Stimulus& stimulus) {
        if (access.address == at(REG_FEAT_OFFER_LOW)) {
            stimulus.restart_cpu(3);
        }
    };
    machine_->run_pass();
    EXPECT_EQ(recording_.take(), (Entries{mark(200, Observed::pass_begin),
                                          write(200, at(REG_HOST_STATUS), 1), cpu_start(300, 3)}));
    EXPECT_EQ(hooks_.before_calls, 2);
    EXPECT_EQ(hooks_.after_calls, 1);
    EXPECT_EQ(machine_->now_ns(), 300);
    machine_->run_pass();
    EXPECT_EQ(recording_.take(), (Entries{write(300, at(REG_EV_PENDING), 0xFF),
                                          write(400, at(REG_QUEUE_PENDING), 0x1F)}));
}

TEST_F(MachineTest, RestartAfterAnAccessFollowsIt) {
    power_on({writes(REG_HOST_STATUS, 1), writes(REG_FEAT_OFFER_LOW, 5)}, true);
    machine_->run_pass();
    static_cast<void>(recording_.take());
    hooks_.on_after = [](const Access& access, Stimulus& stimulus) {
        if (access.address == at(REG_HOST_STATUS)) {
            stimulus.restart_cpu(2);
        }
    };
    machine_->run_pass();
    EXPECT_EQ(recording_.take(), (Entries{mark(200, Observed::pass_begin),
                                          write(200, at(REG_HOST_STATUS), 1), cpu_start(200, 2)}));
    EXPECT_EQ(machine_->now_ns(), 300);
}

TEST_F(MachineTest, RestartInTheStartSequence) {
    power_on({}, true);
    hooks_.on_before = [&](const Access& access, Stimulus& stimulus) {
        if (access.address == at(REG_QUEUE_PENDING) && hooks_.before_calls == 2) {
            stimulus.restart_cpu(2);
            stimulus.restart_cpu(1);
        }
    };
    machine_->run_pass();
    machine_->run_pass();
    EXPECT_EQ(recording_.take(), (Entries{write(0, at(REG_EV_PENDING), 0xFF), cpu_start(100, 2),
                                          cpu_start(100, 1), write(100, at(REG_EV_PENDING), 0xFF),
                                          write(200, at(REG_QUEUE_PENDING), 0x1F)}));
    EXPECT_EQ(stand_in_seen().starts, 2);
}

TEST_F(MachineTest, FirmwareRestartsItself) {
    power_on({writes(REG_SW_RESTART, 0x52535430), writes(REG_HOST_STATUS, 1)}, true);
    machine_->run_pass();
    machine_->run_pass();
    machine_->run_pass();
    pass_.front() = writes(REG_PANIC, 0);
    play(true);
    machine_->run_pass();
    Entries starts = recording_.take();
    EXPECT_EQ(std::ranges::count(starts, at(REG_HOST_STATUS), &Entry::address), 0);
    std::erase_if(starts, [](const Entry& entry) { return entry.kind != Observed::cpu_start; });
    EXPECT_EQ(starts, (Entries{cpu_start(200, 2), cpu_start(500, 3)}));
    EXPECT_EQ(hooks_.after_calls, 6);
}

/// Feeds at 200 ns, then reads for longer than the watchdog allows.
class WatchdogInAPass : public MachineTest {
  public:
    /// The pass begins at `begin_ns` with the feed. The watchdog expires `offset_ns`
    /// after an access.
    Entries run(std::uint64_t offset_ns) {
        run_into_the_wait();
        const std::uint64_t begin_ns = kPeriod - 1'000 - offset_ns;
        machine_->run_until(begin_ns);
        pass_ = std::vector<stand_in_step>(30, reads(REG_BOOT_COUNT));
        play(true);
        machine_->raise_event(EVENT_MBOX);
        machine_->run_pass();
        Entries entries = recording_.take();
        const auto last = entries.end() - std::min<std::ptrdiff_t>(2, std::ssize(entries));
        return {last, entries.end()};
    }
};

TEST_F(WatchdogInAPass, ExpiresAtAnAccess) {
    EXPECT_EQ(run(0), (Entries{read(kPeriod - 100, at(REG_BOOT_COUNT), 1), cpu_start(kPeriod, 1)}));
    EXPECT_EQ(machine_->now_ns(), kPeriod);
}

TEST_F(WatchdogInAPass, ExpiresBetweenTwoAccesses) {
    EXPECT_EQ(run(50), (Entries{read(kPeriod - 50, at(REG_BOOT_COUNT), 1), cpu_start(kPeriod, 1)}));
    EXPECT_EQ(machine_->now_ns(), kPeriod + 50);
}

TEST_F(MachineTest, WatchdogExpiresInTheWait) {
    run_into_the_wait();
    machine_->run_pass();
    EXPECT_EQ(recording_.take(), Entries{cpu_start(kPeriod, 1)});
    EXPECT_EQ(machine_->now_ns(), kPeriod);

    // run_until goes on with the next start, and stops before what is due at its end.
    machine_->run_until(2 * kPeriod);
    EXPECT_EQ(recording_.take().back(), mark(kPeriod + 300, Observed::wait_begin));
    machine_->run_until((2 * kPeriod) + 1);
    EXPECT_EQ(recording_.take().front(), cpu_start(2 * kPeriod, 1));
}

TEST_F(MachineTest, WatchdogExpiresBetweenTwoPasses) {
    power_on({reads(REG_BOOT_COUNT)}, true);
    machine_->run_until(kPeriod);
    static_cast<void>(recording_.take());
    machine_->run_pass();
    EXPECT_EQ(recording_.take(), Entries{cpu_start(kPeriod, 1)});
}

TEST_F(MachineTest, RestartFromOutsideCutsTheWait) {
    run_into_the_wait();
    machine_->restart_cpu(2);
    machine_->run_pass();
    EXPECT_EQ(recording_.take(), (Entries{cpu_start(300, 2), write(300, at(REG_EV_PENDING), 0xFF),
                                          write(400, at(REG_QUEUE_PENDING), 0x1F)}));
}

TEST_F(MachineTest, FaultyAccessGivesZeroAndGoesOn) {
    power_on({reads(REG_LINK_RATE), reads(REG_CC_DONE), reads(REG_BOOT_COUNT)}, true);
    machine_->run_pass();
    static_cast<void>(recording_.take());
    machine_->run_pass();
    EXPECT_EQ(recording_.take(),
              (Entries{mark(200, Observed::pass_begin), read(200, at(REG_LINK_RATE), 1'000'000),
                       read(300, at(REG_CC_DONE), 0), fault(300, at(REG_CC_DONE)),
                       read(400, at(REG_BOOT_COUNT), 1), mark(500, Observed::pass_end)}));
}

TEST_F(MachineTest, SecondMachineIsAFault) {
    power_on({});
    Recording second_recording;
    {
        const auto second = make_machine(Profile::small, {}, second_recording, hooks_);
        EXPECT_EQ(second_recording.take(), (Entries{cpu_start(0, 0), fault(0)}));
    }
    machine_.reset();
    second_recording.restart();
    const auto third = make_machine(Profile::small, {}, second_recording, hooks_);
    EXPECT_EQ(second_recording.take(), Entries{cpu_start(0, 0)});
}

// --- Frames

constexpr std::uint32_t kShort = DROP_BASE + 2;

// The CPU waits with nothing pending: a frame passes and does not end the wait.
TEST_F(MachineTest, FramesPassDuringTheWait) {
    run_into_the_wait();
    static_cast<void>(machine_->receive(Frame(1), 300, 0));
    static_cast<void>(machine_->receive(Frame(1), 1'000, 50));
    static_cast<void>(machine_->receive(Frame(1), 2'000, 0));
    machine_->run_until(2'000);
    EXPECT_EQ(machine_->now_ns(), 2'000);
    EXPECT_EQ(recording_.take(), (Entries{begin(300, 0, 0), end(300, 0, kShort), begin(1'000, 1, 0),
                                          end(1'050, 1, kShort)}));
    // What was due at 2,000 ns comes before a later time is reached.
    machine_->run_until(2'001);
    EXPECT_EQ(recording_.take(), (Entries{begin(2'000, 2, 0), end(2'000, 2, kShort)}));
}

// The end of an old frame ends the wait. A frame that arrives then follows the first access.
TEST_F(MachineTest, TableEventEndsTheWait) {
    power_on_with({writes(REG_EV_PENDING, 0xFF), writes(REG_QUEUE_PENDING, 0x1F),
                   writes(REG_TBL_CTL, 1), writes(REG_TBL_CTL, 2), writes(REG_EV_PENDING, 0xFF)},
                  {reads(REG_EV_PENDING), reads(REG_TBL_OLDEST)}, false);
    static_cast<void>(machine_->receive(Frame(1), 0, 5'000));
    static_cast<void>(machine_->receive(Frame(1), 5'000, 0));
    machine_->run_pass();
    machine_->run_pass();
    EXPECT_EQ(recording_.take().back(), mark(700, Observed::wait_begin));
    machine_->run_pass();
    EXPECT_EQ(recording_.take(),
              (Entries{end(5'000, 0, kShort), level(5'000, at(REG_TBL_OLDEST), 1),
                       event(5'000, EVENT_TABLE), mark(5'000, Observed::wait_end),
                       mark(5'000, Observed::pass_begin),
                       read(5'000, at(REG_EV_PENDING), bit(EVENT_TABLE)), begin(5'000, 1, 1),
                       end(5'000, 1, kShort), read(5'100, at(REG_TBL_OLDEST), 1),
                       mark(5'200, Observed::pass_end), mark(5'200, Observed::wait_begin)}));
}

// Step 5 of Scheduler: frames sent around an access at its own time follow it.
TEST_F(MachineTest, FramesSentAroundAnAccessFollowIt) {
    power_on({reads(REG_BOOT_COUNT)}, true);
    machine_->run_pass();
    static_cast<void>(recording_.take());
    hooks_.on_before = [](const Access& /*access*/, Stimulus& stimulus) {
        static_cast<void>(stimulus.receive(Frame(1), stimulus.now_ns(), 100));
        stimulus.read_config();
    };
    hooks_.on_after = [](const Access& /*access*/, Stimulus& stimulus) {
        static_cast<void>(stimulus.receive(Frame(1), stimulus.now_ns(), 0));
        EXPECT_EQ(stimulus.active_word(SET_PAIRS), 1);
    };
    machine_->run_pass();
    Entries entries = recording_.take();
    std::erase_if(entries, [](const Entry& e) { return e.kind == Observed::config_read; });
    EXPECT_EQ(entries, (Entries{mark(200, Observed::pass_begin), read(200, at(REG_BOOT_COUNT), 1),
                                begin(200, 0, 0), begin(200, 1, 0), end(200, 1, kShort),
                                mark(300, Observed::pass_end)}));
}

// A restart instead of the access takes no time, so the frame waits for the next access.
TEST_F(MachineTest, FrameAtARestartFollowsTheNextAccess) {
    power_on({reads(REG_BOOT_COUNT)}, true);
    machine_->run_pass();
    static_cast<void>(recording_.take());
    static_cast<void>(machine_->receive(Frame(1), 200, 0));
    hooks_.on_before = [](const Access& access, Stimulus& stimulus) {
        if (!access.write) {
            stimulus.restart_cpu(2);
        }
    };
    machine_->run_pass();
    EXPECT_EQ(recording_.take(), (Entries{mark(200, Observed::pass_begin), cpu_start(200, 2)}));
    machine_->run_pass();
    EXPECT_EQ(recording_.take(),
              (Entries{write(200, at(REG_EV_PENDING), 0xFF), begin(200, 0, 0), end(200, 0, kShort),
                       write(300, at(REG_QUEUE_PENDING), 0x1F)}));
}

// A restart at each of 100 accesses, before and after it.
TEST_F(MachineTest, RestartAtEveryAccess) {
    power_on(std::vector<stand_in_step>(100, reads(REG_BOOT_COUNT)), true);
    std::uint32_t restarts = 0;
    for (const bool before : {true, false}) {
        for (int access = 1; access <= 100; ++access) {
            machine_->run_pass();  // The start sequence.
            hooks_.reset();
            const auto restart = [&](const Access& /*access*/, Stimulus& stimulus) {
                if ((before ? hooks_.before_calls : hooks_.after_calls) == access) {
                    stimulus.restart_cpu(2);
                }
            };
            (before ? hooks_.on_before : hooks_.on_after) = restart;
            static_cast<void>(recording_.take());
            machine_->run_pass();
            ++restarts;
            const Entries entries = recording_.take();
            EXPECT_EQ(entries.back().kind, Observed::cpu_start);
            // pass_begin, the reads and cpu_start.
            EXPECT_EQ(entries.size(), static_cast<std::size_t>(access) + (before ? 1 : 2));
            hooks_.reset();
        }
    }
    EXPECT_EQ(stand_in_seen().starts, restarts);
}

}  // namespace
}  // namespace nic
