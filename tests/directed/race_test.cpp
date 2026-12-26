#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "bench.hpp"
#include "host/checks/journal.hpp"
#include "host/checks/spec.hpp"
#include "interface/registers.h"
#include "stimuli.hpp"

// W-RAC-12: the level changes around the clear.
namespace directed {
namespace {

namespace spec = nic::checks::spec;
using nic::checks::PassRecord;

nic::Access as_access(const nic::checks::Access& access) {
    return {.address = access.address, .value = access.value, .write = access.write};
}

/// When the change comes, counted from the clear of run 9.
enum class When : std::uint8_t { before_the_clear, after_the_clear, one_access_later };

class W_RAC_12 : public Row, public testing::WithParamInterface<std::uint32_t> {
  protected:
    /// The event is raised in the wait, and its change is placed in run 9.
    void run_with_change(Bench& bench, When when) {
        const std::uint32_t event = GetParam();
        bench.raise(event);
        bool cleared = false;
        bool changed = false;
        bool seen = false;
        const auto change = [&] {
            changed = true;
            bench.change(event);
            // Not after the drain, because a later stage empties the slot before.
            seen = bench.value(change_of(event).address) == change_of(event).value;
        };
        bench.on_before = [&](const nic::Access& access) {
            if (when == When::before_the_clear && !changed && clears(access, event)) {
                change();
            }
        };
        bench.on_after = [&](const nic::Access& access) {
            const bool clear = clears(access, event);
            if (!changed && (when == When::after_the_clear ? clear : cleared)) {
                change();
            }
            cleared = cleared || clear;
        };
        bench.drain();
        trigger(seen, "the level changed in run 9");
    }

    /// The new level as this pass read it last.
    [[nodiscard]] static std::optional<std::uint32_t> last_level(const PassRecord& pass) {
        std::optional<std::uint32_t> value;
        for (const auto& access : pass.accesses) {
            if (!access.write && access.address == change_of(GetParam()).address) {
                value = access.value;
            }
        }
        return value;
    }

    /// From stage 2 on the first run that reads the full slot answers the unknown
    /// command, and the next run only finds the slot empty.
    static void expect_answer(const Bench& bench) {
        if (GetParam() != EVENT_CTRL || built_stage() < 2) {
            return;
        }
        constexpr std::uint32_t kError = 0x00010001;
        EXPECT_EQ(bench.answers(), std::vector{kError});
        std::uint64_t run = 9;
        while (run < 11 && last_level(bench.run(run)) == 0U) {
            ++run;
        }
        EXPECT_EQ(bench.run(run).written(spec::reg(REG_CC_DONE)), std::vector{kError})
            << "run " << run << " reads the full slot";
        EXPECT_EQ(last_level(bench.run(run + 1)), 0U);
        expect_only_service(bench.run(run + 1));
    }

    /// The pass writes nothing but the clear, WDOG_FEED and what the event asks for.
    static void expect_only_service(const PassRecord& pass) {
        const std::uint32_t event = GetParam();
        for (const auto& access : pass.accesses) {
            const bool trace =
                access.address >= 0x40030FF8 && access.address < 0x40031800 && event != EVENT_CTRL;
            const bool expected = clears(as_access(access), event) ||
                                  access.address == spec::reg(REG_WDOG_FEED) || trace ||
                                  (access.address == spec::reg(REG_HOST_STATUS) &&
                                   access.value == 0 && event == EVENT_LINK);
            EXPECT_TRUE(!access.write || expected)
                << "run " << pass.run << " writes " << access.value << " to " << access.address;
        }
    }

    /// Whether the pass answers the command or the request, as later stages do.
    [[nodiscard]] static bool answers(const PassRecord& pass) {
        return !pass.written(spec::reg(REG_CC_DONE)).empty() ||
               !pass.written(spec::reg(REG_MB_DONE)).empty();
    }

    /// The runs from 9 on serve the event, `count` of them. An answer in the last one
    /// changes the level again, so one more run may find the slot empty.
    static void expect_runs(const Bench& bench, std::size_t count) {
        const std::vector<std::uint32_t> events = bench.start().events(9, 100);
        const bool one_more = events.size() == count + 1 && answers(bench.run(8 + count));
        EXPECT_EQ(events, std::vector(count + (one_more ? 1 : 0), GetParam()));
    }

    /// Run 10 has the bit again and changes nothing.
    static void expect_harmless(const Bench& bench) {
        const std::uint32_t event = GetParam();
        const PassRecord pass = bench.run(10);
        EXPECT_EQ(pass.event, event);
        EXPECT_EQ(pass.pending, spec::bit(event));
        if (answers(bench.run(9))) {
            EXPECT_EQ(last_level(pass).value_or(1) & 1U, 0U) << "the slot is still full";
        } else {
            EXPECT_EQ(last_level(pass), change_of(event).value);
        }
        expect_only_service(pass);
    }
};

INSTANTIATE_TEST_SUITE_P(Event, W_RAC_12,
                         testing::Values(EVENT_HOST, EVENT_CTRL, EVENT_TABLE, EVENT_MBOX,
                                         EVENT_LINK),
                         event_name);

TEST_P(W_RAC_12, ChangeBetweenClearAndRead) {
    Bench bench;
    bench.clear_start();
    run_with_change(bench, When::after_the_clear);
    expect_runs(bench, 2);
    EXPECT_EQ(last_level(bench.run(9)), change_of(GetParam()).value);
    expect_harmless(bench);
    expect_answer(bench);
    bench.finish();
}

TEST_P(W_RAC_12, NeighborBeforeTheClear) {
    Bench bench;
    bench.clear_start();
    run_with_change(bench, When::before_the_clear);
    expect_runs(bench, 1);
    EXPECT_EQ(last_level(bench.run(9)), change_of(GetParam()).value);
    expect_answer(bench);
    bench.finish();
}

TEST_P(W_RAC_12, NeighborOneAccessLater) {
    Bench bench;
    bench.clear_start();
    run_with_change(bench, When::one_access_later);
    expect_runs(bench, 2);
    if (!answers(bench.run(9))) {
        EXPECT_EQ(last_level(bench.run(10)), change_of(GetParam()).value);
    }
    expect_answer(bench);
    bench.finish();
}

/// The same race, but nothing before the wait is judged, not even the order of its runs.
TEST_P(W_RAC_12, NeighborJudgedAfterTheClearStart) {
    Bench bench;
    bench.suite().judge(false);
    bench.drain();
    bench.suite().judge(true);
    run_with_change(bench, When::after_the_clear);
    expect_runs(bench, 2);
    expect_answer(bench);
    bench.finish();
}

}  // namespace
}  // namespace directed
