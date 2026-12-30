#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "bench.hpp"
#include "driver.hpp"
#include "host/checks/journal.hpp"
#include "host/checks/spec.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"
#include "ring_driver.hpp"
#include "ring_row.hpp"

/// What the rows about the life of a queue have in common: docs/verification/stage-3.md,
/// *Queue commands*.
namespace directed {

inline constexpr std::uint32_t kStart = 1;
inline constexpr std::uint32_t kStop = 2;
inline constexpr std::uint32_t kAbort = 3;
inline constexpr std::uint32_t kResume = 4;
inline constexpr std::uint32_t kRelease = 5;
inline constexpr std::uint32_t kForce = 6;
/// A command that the device has refused, and the race that explains it.
[[nodiscard]] constexpr std::uint32_t refused(std::uint32_t command, std::uint32_t race) {
    return command | (race << 8U);
}

inline constexpr std::uint64_t kStuck = nic::DmaTiming::STUCK;
inline constexpr std::uint64_t kLongest = 200 * kMicrosecond;
/// The deadline of the reconciler, and what a check of it allows on both sides.
inline constexpr std::uint64_t kDeadline = 20 * kMillisecond;
inline constexpr std::uint64_t kTolerance = 100 * kMicrosecond;

class LifeRow : public RingRow {
  protected:
    using PassRecord = nic::checks::PassRecord;

    /// The first and the last of a list. Without one the test fails and goes on.
    template <typename Value>
    static Value first(const std::vector<Value>& all) {
        return all.empty() ? missing<Value>() : all.front();
    }
    template <typename Value>
    static Value last(const std::vector<Value>& all) {
        return all.empty() ? missing<Value>() : all.back();
    }

    struct Command {
        std::uint64_t time_ns = 0;  ///< Since the mark.
        std::uint32_t queue = 0;
        std::uint32_t command = 0;  ///< With the race if it was refused.
    };
    /// Every write to a Q_CMD since the mark.
    static std::vector<Command> commands(const RingDriver& driver) {
        namespace spec = nic::checks::spec;
        std::vector<Command> found;
        for (const nic::Observation& entry : driver.record().all()) {
            const auto place = spec::queue_register(entry.address, driver.control() + 1);
            if (!place || place->offset != REG_Q_CMD) {
                continue;
            }
            if (entry.kind == nic::Observed::write) {
                found.push_back({.time_ns = entry.time_ns - driver.marked_ns(),
                                 .queue = place->queue,
                                 .command = entry.value});
            } else if (entry.kind == nic::Observed::refused && !found.empty()) {
                found.back().command = refused(found.back().command, entry.value);
            }
        }
        return found;
    }
    /// Those of one queue.
    static Values commands(const RingDriver& driver, std::uint32_t queue) {
        Values values;
        for (const Command& each : commands(driver)) {
            if (each.queue == queue) {
                values.push_back(each.command);
            }
        }
        return values;
    }
    /// How often this command was written, over all queues.
    static std::size_t total(const RingDriver& driver, std::uint32_t command) {
        return static_cast<std::size_t>(
            std::ranges::count(commands(driver), command, &Command::command));
    }
    /// The time of the first one since the mark. Fails the test if there is none.
    static std::uint64_t time_of(const RingDriver& driver, std::uint32_t queue,
                                 std::uint32_t command) {
        for (const Command& each : commands(driver)) {
            if (each.queue == queue && (each.command & 0xFFU) == command) {
                return each.time_ns;
            }
        }
        ADD_FAILURE() << "queue " << queue << " got no command " << command;
        return 0;
    }

    [[nodiscard]] static bool writes(const nic::Access& access, std::uint32_t queue,
                                     std::uint32_t command) {
        return access.write && access.value == command &&
               access.address == nic::checks::spec::queue_reg(queue, REG_Q_CMD);
    }
    /// Does this once, in the instant before the firmware writes the command.
    static void before_command(RingDriver& driver, std::uint32_t queue, std::uint32_t command,
                               std::function<void()> act) {
        driver.bench().on_before = [queue, command, act = std::move(act),
                                    done = false](const nic::Access& access) mutable {
            if (!done && writes(access, queue, command)) {
                done = true;
                act();
            }
        };
    }
    /// The same in the instant after it.
    static void after_command(RingDriver& driver, std::uint32_t queue, std::uint32_t command,
                              std::function<void()> act) {
        driver.bench().on_after = [queue, command, act = std::move(act),
                                   done = false](const nic::Access& access) mutable {
            if (!done && writes(access, queue, command)) {
                done = true;
                act();
            }
        };
    }

    /// Runs in steps of 1 us until the queue is in this state, 100 ms at most.
    static void run_until_state(RingDriver& driver, std::uint32_t queue, std::uint32_t state) {
        constexpr int kSteps = 100'000;
        for (int step = 0; step < kSteps && driver.queue_value(queue, REG_Q_STATE) != state;
             ++step) {
            driver.run_for(kMicrosecond);
        }
        EXPECT_EQ(driver.queue_value(queue, REG_Q_STATE), state) << "queue " << queue;
    }

    /// The passes that have begun since the mark.
    static std::vector<PassRecord> passes(const RingDriver& driver) {
        const auto marked_us = static_cast<std::uint32_t>(driver.marked_ns() / kMicrosecond);
        std::vector<PassRecord> found;
        std::ranges::copy_if(driver.bench().start().passes, std::back_inserter(found),
                             [&](const PassRecord& pass) {
                                 return pass.event && pass.time.value_or(0) >= marked_us;
                             });
        return found;
    }
    /// The first pass since the mark that writes this command for the queue.
    static PassRecord pass_of(const RingDriver& driver, std::uint32_t queue,
                              std::uint32_t command) {
        const std::uint32_t address = nic::checks::spec::queue_reg(queue, REG_Q_CMD);
        for (const PassRecord& pass : passes(driver)) {
            if (std::ranges::contains(pass.written(address), command)) {
                return pass;
            }
        }
        ADD_FAILURE() << "no pass writes command " << command << " for queue " << queue;
        return {};
    }
    /// What this pass writes to the Q_CMD of the queue.
    static Values commands_in(const PassRecord& pass, std::uint32_t queue) {
        return pass.written(nic::checks::spec::queue_reg(queue, REG_Q_CMD));
    }
    /// D(state, queue): the pass time of the first call that reads this state, since the
    /// mark, in ns since the mark. The time is cut to whole us.
    static std::uint64_t first_read_ns(const RingDriver& driver, std::uint32_t queue,
                                       std::uint32_t state) {
        const std::uint32_t address = nic::checks::spec::queue_reg(queue, REG_Q_STATE);
        for (const PassRecord& pass : passes(driver)) {
            if (pass.event != EVENT_TIMER && pass.read(address) == state) {
                return (std::uint64_t{pass.time.value_or(0)} * kMicrosecond) - driver.marked_ns();
            }
        }
        ADD_FAILURE() << "no pass reads state " << state << " of queue " << queue;
        return 0;
    }
    /// The command comes 20 ms after the first read of the state before it.
    static void expect_at_deadline(const RingDriver& driver, std::uint32_t queue,
                                   std::uint32_t command) {
        const std::uint64_t begin_ns =
            first_read_ns(driver, queue, command == kAbort ? kStopping : kAborting);
        const std::uint64_t time_ns = time_of(driver, queue, command);
        EXPECT_GE(time_ns, begin_ns + kDeadline - kTolerance);
        EXPECT_LE(time_ns, begin_ns + kDeadline + kTolerance);
    }

    /// How often the firmware has written this register since the mark, and what.
    static Values written(const RingDriver& driver, std::uint32_t offset) {
        return driver.record().values(nic::Observed::write, nic::checks::spec::reg(offset));
    }
    static Times write_times(const RingDriver& driver, std::uint32_t offset) {
        return driver.record().times(nic::Observed::write, nic::checks::spec::reg(offset));
    }
    /// One reset: RELEASE of the last queue, then BEGIN, DEFAULTS and COMMIT, then
    /// RESET_DONE, once and before this time. Returns when it was.
    static std::uint64_t expect_one_reset(const RingDriver& driver, std::uint64_t before_ns) {
        const Times done = write_times(driver, REG_RESET_DONE);
        const Values table = written(driver, REG_TBL_CTL);
        const Times table_ns = write_times(driver, REG_TBL_CTL);
        if (done.size() != 1 || table.size() < 3) {
            ADD_FAILURE() << done.size() << " writes of RESET_DONE, " << table.size()
                          << " of TBL_CTL";
            return 0;
        }
        const std::size_t begin = table.size() - 3;
        EXPECT_EQ((Values{table[begin], table[begin + 1], table[begin + 2]}), (Values{1, 3, 2}));
        EXPECT_GT(table_ns[begin], last_release_ns(driver));
        EXPECT_GT(done[0], table_ns[begin + 2]);
        EXPECT_LT(done[0], before_ns);
        return done[0];
    }
    /// A refused command: the bit is cleared again, nothing is reported and the CPU goes on.
    static void expect_no_trace_of_misuse(RingDriver& driver) {
        EXPECT_EQ(driver.card().peek(REG_ERR_STICKY), 0U);
        EXPECT_EQ(driver.card().peek(REG_EVT_HEAD), 0U);
        EXPECT_EQ(driver.card().peek(REG_BOOT_COUNT), 1U);
    }

  private:
    template <typename Value>
    static Value missing() {
        ADD_FAILURE() << "the list is empty";
        return static_cast<Value>(~Value{0});
    }
    static std::uint64_t last_release_ns(const RingDriver& driver) {
        std::uint64_t last = 0;
        for (const Command& each : commands(driver)) {
            last = each.command == kRelease ? each.time_ns : last;
        }
        return last;
    }
};

}  // namespace directed
