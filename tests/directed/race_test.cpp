#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <vector>

#include "bench.hpp"
#include "host/checks/journal.hpp"
#include "host/checks/spec.hpp"
#include "interface/registers.h"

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
        const auto change = [&] {
            changed = true;
            bench.change(event);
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
        trigger(changed && bench.value(level_of(event).changed) == level_of(event).changed_value,
                "the level changed in run 9");
    }

    /// The new level as this pass read it last.
    [[nodiscard]] static std::optional<std::uint32_t> last_level(const PassRecord& pass) {
        std::optional<std::uint32_t> value;
        for (const auto& access : pass.accesses) {
            if (!access.write && access.address == level_of(GetParam()).changed) {
                value = access.value;
            }
        }
        return value;
    }

    /// Run 10 has the bit again and changes nothing.
    static void expect_harmless(const PassRecord& pass) {
        const std::uint32_t event = GetParam();
        EXPECT_EQ(pass.event, event);
        EXPECT_EQ(pass.pending, spec::bit(event));
        EXPECT_EQ(last_level(pass), level_of(event).changed_value);
        for (const auto& access : pass.accesses) {
            const bool trace = access.address >= 0x40030FF8 && access.address < 0x40031800;
            const bool expected = clears(as_access(access), event) ||
                                  access.address == spec::reg(REG_WDOG_FEED) || trace ||
                                  (access.address == spec::reg(REG_HOST_STATUS) &&
                                   access.value == 0 && event == EVENT_LINK);
            EXPECT_TRUE(!access.write || expected)
                << "run 10 writes " << access.value << " to " << access.address;
        }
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
    EXPECT_EQ(bench.start().events(9, 100), (std::vector{GetParam(), GetParam()}));
    EXPECT_EQ(last_level(bench.run(9)), level_of(GetParam()).changed_value);
    expect_harmless(bench.run(10));
    bench.finish();
}

TEST_P(W_RAC_12, NeighborBeforeTheClear) {
    Bench bench;
    bench.clear_start();
    run_with_change(bench, When::before_the_clear);
    EXPECT_EQ(bench.start().events(9, 100), std::vector{GetParam()});
    EXPECT_EQ(last_level(bench.run(9)), level_of(GetParam()).changed_value);
    bench.finish();
}

TEST_P(W_RAC_12, NeighborOneAccessLater) {
    Bench bench;
    bench.clear_start();
    run_with_change(bench, When::one_access_later);
    EXPECT_EQ(bench.start().events(9, 100), (std::vector{GetParam(), GetParam()}));
    EXPECT_EQ(last_level(bench.run(10)), level_of(GetParam()).changed_value);
    bench.finish();
}

/// The same race, but nothing before the wait is judged.
TEST_P(W_RAC_12, NeighborJudgedAfterTheClearStart) {
    Bench bench;
    bench.suite().judge(false);
    bench.clear_start();
    bench.suite().judge(true);
    run_with_change(bench, When::after_the_clear);
    EXPECT_EQ(bench.start().events(9, 100), (std::vector{GetParam(), GetParam()}));
    bench.finish();
}

}  // namespace
}  // namespace directed
