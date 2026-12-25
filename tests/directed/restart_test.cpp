#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "bench.hpp"
#include "host/checks/check.hpp"
#include "host/checks/journal.hpp"
#include "host/checks/restart_check.hpp"
#include "host/checks/spec.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"

// W-CPU-08, W-CPU-17 and W-CPU-19: what a CPU start leaves and does.
namespace directed {
namespace {

namespace spec = nic::checks::spec;
using nic::checks::CheckId;
using Values = std::vector<std::uint32_t>;

class W_CPU_08 : public Row {
  protected:
    /// The whole record of one run with this fill pattern.
    std::vector<nic::Observation> record(std::uint8_t fill, bool restart) {
        nic::PowerOn options;
        options.state_fill = fill;
        Bench bench{options};
        bench.keep_entries();
        bench.machine().run_until(1'000'000);
        bench.change(EVENT_LINK);
        bench.machine().run_until(5'000'000);
        if (restart) {
            bench.machine().restart_cpu(2);
            bench.machine().run_until(6'000'000);
            bench.change(EVENT_QUEUE);
            bench.machine().run_until(25'000'000);
        }
        trigger(bench.journal().starts().size() == (restart ? 2 : 1),
                restart ? "the CPU restarted" : "one CPU start");
        bench.finish();
        return bench.entries();
    }

    void expect_equal(bool restart) {
        const auto zeros = record(0x00, restart);
        for (const std::uint8_t fill : {std::uint8_t{0xA5}, std::uint8_t{0xFF}}) {
            const auto difference = nic::checks::first_difference(zeros, record(fill, restart));
            EXPECT_FALSE(difference) << "fill " << int{fill} << ": " << difference.value_or("");
        }
    }
};

TEST_F(W_CPU_08, EqualRecordsForEveryFill) { expect_equal(true); }

TEST_F(W_CPU_08, NeighborColdStart) { expect_equal(false); }

std::string profile_name(const testing::TestParamInfo<nic::Profile>& info) {
    return info.param == nic::Profile::small ? "small" : "primary";
}

class W_CPU_17 : public Row, public testing::WithParamInterface<nic::Profile> {
  protected:
    /// Power-on, and a restart with cause 2 at S + 5 ms.
    static void run(Bench& bench) {
        bench.clear_start();
        bench.machine().run_until(5'000'000);
        bench.machine().restart_cpu(2);
        for (int call = 0; call < 10; ++call) {
            bench.machine().run_pass();
        }
    }

    static void expect_start(const Bench& bench, std::size_t index) {
        const nic::checks::StartRecord& start = bench.start(index);
        const auto& sequence = start.sequence;
        const std::uint32_t time = sequence.time.value_or(0);
        EXPECT_EQ(sequence.written(spec::reg(REG_FEAT_OFFER_LOW)), Values{0x00CF0020});
        EXPECT_EQ(sequence.written(spec::reg(REG_FEAT_OFFER_HIGH)), Values{0x10200001});
        EXPECT_EQ(sequence.written(spec::reg(REG_TIMER_CMP)), Values{time + 10'000});
        EXPECT_EQ(sequence.written(spec::reg(REG_FW_STATE)), Values{1});
        EXPECT_EQ(start.events(1, 100), (Values{0, 1, 2, 3, 4, 5, 6, 7}));
        Values pending;
        for (std::uint64_t run = 1; run <= 8; ++run) {
            pending.push_back(bench.run(run, index).pending);
        }
        EXPECT_EQ(pending, (Values{0xDF, 0xDE, 0xDC, 0xD8, 0xD0, 0xC0, 0xC0, 0x80}));
        const std::uint32_t queues = GetParam() == nic::Profile::small ? 0x1F : 0x1FF;
        EXPECT_EQ(bench.run(3, index).read(spec::reg(REG_QUEUE_PENDING)), queues);
        EXPECT_EQ(bench.run(3, index).written(spec::reg(REG_QUEUE_PENDING)), Values{queues});
        EXPECT_FALSE(bench.run(6, index).swept);
        const std::uint32_t rate = GetParam() == nic::Profile::small ? 1'000'000 : 10'000'000;
        EXPECT_EQ(bench.run(8, index).read(spec::reg(REG_LINK_STATE)), 1U);
        EXPECT_EQ(bench.run(8, index).read(spec::reg(REG_LINK_RATE)), rate);
    }

    /// Records `first` to `first` + 3 are those of this start.
    static void expect_trace(const Bench& bench, std::size_t index, std::uint32_t first,
                             std::uint32_t cause) {
        const std::uint32_t base = 0x40031000 + (8 * first);
        EXPECT_EQ(bench.value(base), bench.start(index).sequence.time);
        EXPECT_EQ(bench.value(base + 4), 0xFF01U | (cause << 16U));
        const std::array<std::uint32_t, 3> events = {EVENT_FATAL, EVENT_HOST, EVENT_LINK};
        for (std::uint32_t i = 0; i < events.size(); ++i) {
            EXPECT_EQ(bench.value(base + 8 + (8 * i)), bench.run(events.at(i) + 1, index).time);
            EXPECT_EQ(bench.value(base + 12 + (8 * i)), 0xFF02U | (events.at(i) << 16U));
        }
    }
};

INSTANTIATE_TEST_SUITE_P(Profile, W_CPU_17,
                         testing::Values(nic::Profile::primary, nic::Profile::small), profile_name);

TEST_P(W_CPU_17, PowerOnAndRestart) {
    Bench bench{{}, GetParam()};
    run(bench);
    trigger(bench.journal().starts().size() == 2 && bench.start(1).cause == 2,
            "a second start with cause 2");
    EXPECT_EQ(bench.start().cause, 0U);
    expect_start(bench, 0);
    expect_start(bench, 1);
    expect_trace(bench, 0, 0, 0);
    expect_trace(bench, 1, 4, 2);
    EXPECT_EQ(bench.value(0x40030FFC), 8U);
    EXPECT_EQ(bench.value(spec::reg(REG_HOST_STATUS)), 1U);
    bench.finish();
}

/// Only the start with cause 2 is judged. FEAT_OFFER already holds its value.
TEST_P(W_CPU_17, NeighborJudgedFromTheSecondStart) {
    Bench bench{{}, GetParam()};
    bench.suite().judge(false);
    bench.clear_start();
    bench.machine().run_until(5'000'000);
    bench.suite().judge(true);
    bench.machine().restart_cpu(2);
    for (int call = 0; call < 10; ++call) {
        bench.machine().run_pass();
    }
    trigger(bench.journal().starts().size() == 2, "a second start");
    bench.finish();
}

class W_CPU_19 : public Row {
  protected:
    /// A restart with cause 2 now. The new start is like the first one: TIMER is not
    /// pending, and its first sweep comes 10 ms later and not before.
    static void restart_and_expect(Bench& bench) {
        const std::uint64_t restart_ns = bench.machine().now_ns();
        bench.machine().restart_cpu(2);
        for (int call = 0; call < 10; ++call) {
            bench.machine().run_pass();
        }
        EXPECT_EQ(bench.start(1).time_ns, restart_ns);
        EXPECT_EQ(bench.start(1).events(1, 100), (Values{0, 1, 2, 3, 4, 5, 6, 7}));
        Values pending;
        for (std::uint64_t run = 1; run <= 8; ++run) {
            pending.push_back(bench.run(run, 1).pending);
        }
        EXPECT_EQ(pending, (Values{0xDF, 0xDE, 0xDC, 0xD8, 0xD0, 0xC0, 0xC0, 0x80}));
        const std::uint64_t start_ns =
            std::uint64_t{bench.start(1).sequence.time.value_or(0)} * 1'000;
        bench.machine().run_until(start_ns + 9'900'000);
        EXPECT_EQ(bench.journal().sweeps(), 0U);
        bench.machine().run_until(start_ns + 10'100'000);
        EXPECT_EQ(bench.journal().sweeps(), 1U);
    }

    [[nodiscard]] static bool timer_armed(const Bench& bench) {
        return bench.value(spec::reg(REG_TIMER_ON)) == 1U;
    }
};

/// The first sweep is due one access after the restart.
TEST_F(W_CPU_19, RightBeforeTheTimer) {
    Bench bench;
    bench.clear_start();
    const std::uint64_t due_ns =
        (std::uint64_t{bench.start().sequence.time.value_or(0)} + 10'000) * 1'000;
    bench.machine().run_until(due_ns - 100);
    trigger(timer_armed(bench) && bench.machine().now_ns() == due_ns - 100,
            "the timer is due 100 ns after the restart");
    restart_and_expect(bench);
    bench.finish();
}

TEST_F(W_CPU_19, WithTheTimerBitSet) {
    Bench bench;
    bench.clear_start();
    bench.machine().run_until(5'000'000);
    bench.raise(EVENT_TIMER);
    trigger(bench.value(spec::reg(REG_EV_PENDING)) == spec::bit(EVENT_TIMER),
            "TIMER is pending at the restart");
    restart_and_expect(bench);
    bench.finish();
}

/// The start sequence sets the timer anew before the old time comes.
TEST_F(W_CPU_19, NeighborLongBeforeTheTimer) {
    Bench bench;
    bench.clear_start();
    bench.machine().run_until(5'000'000);
    trigger(timer_armed(bench), "the timer is due 5 ms after the restart");
    restart_and_expect(bench);
    bench.finish();
}

class W_CPU_17_Hardware : public Row {
  protected:
    void expect_only_feeding(const nic::PowerOn& options) {
        Bench bench{options};
        bench.machine().run_pass();
        for (int pass = 0; pass < 20; ++pass) {
            bench.machine().run_pass();
        }
        trigger(bench.journal().starts().size() == 1, "a start on wrong hardware");
        const auto& start = bench.start();
        std::uint32_t writes = 0;
        for (const auto& access : start.sequence.accesses) {
            if (access.write) {
                ++writes;
                EXPECT_EQ(access.address, spec::reg(REG_FW_STATE));
                EXPECT_EQ(access.value, 2U);
            }
        }
        EXPECT_EQ(writes, 1U);
        EXPECT_EQ(start.passes.size(), 20U);
        for (const auto& pass : start.passes) {
            ASSERT_EQ(pass.accesses.size(), 1U);
            EXPECT_EQ(pass.accesses.front().address, spec::reg(REG_WDOG_FEED));
            EXPECT_TRUE(pass.accesses.front().write);
        }
        bench.finish({CheckId::harness, CheckId::registers, CheckId::restart});
    }
};

TEST_F(W_CPU_17_Hardware, NeighborWrongId) {
    nic::PowerOn options;
    options.hw_id = 0x4E494332;
    expect_only_feeding(options);
}

TEST_F(W_CPU_17_Hardware, NeighborWrongVersion) {
    nic::PowerOn options;
    options.interface_version = 2;
    expect_only_feeding(options);
}

}  // namespace
}  // namespace directed
