#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <optional>
#include <ostream>
#include <set>
#include <string>
#include <vector>

#include "bench.hpp"
#include "host/checks/journal.hpp"
#include "host/checks/spec.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"

// W-LOP-11, W-LOP-14 and W-LOP-17: the order of clear, level and pending bit, and lost
// events.
namespace directed {
namespace {

namespace spec = nic::checks::spec;
using nic::checks::PassRecord;
using Values = std::vector<std::uint32_t>;

/// The place of the first read of this address with this value.
std::optional<std::size_t> place_of(const PassRecord& pass, std::uint32_t address,
                                    std::optional<std::uint32_t> value = {}) {
    for (std::size_t i = 0; i < pass.accesses.size(); ++i) {
        const auto& access = pass.accesses.at(i);
        if (!access.write && access.address == address && (!value || access.value == *value)) {
            return i;
        }
    }
    return std::nullopt;
}

std::size_t place_of_clear(const PassRecord& pass) {
    const auto found = std::ranges::find_if(pass.accesses, [&](const auto& access) {
        return clears({access.address, access.value, access.write}, pass.event.value_or(0));
    });
    return static_cast<std::size_t>(std::distance(pass.accesses.begin(), found));
}

/// Every level of the event is read, and not before its clear.
void expect_reads_behind_the_clear(const PassRecord& pass) {
    const std::uint32_t event = pass.event.value_or(0);
    const std::size_t clear = place_of_clear(pass);
    for (const std::uint32_t address : levels_of(event)) {
        const std::uint32_t queue = (address - spec::queue_reg(0, 0)) / REG_QUEUE_STRIDE;
        if (event == EVENT_QUEUE && (pass.queues & (1U << queue)) == 0) {
            continue;
        }
        const auto read = place_of(pass, address);
        ASSERT_TRUE(read) << "run " << pass.run << " does not read " << address;
        EXPECT_GT(*read, clear) << "run " << pass.run << " reads " << address;
    }
}

class W_LOP_11 : public Row {};

TEST_F(W_LOP_11, TheClearComesFirst) {
    // A power-on for each change, so that no queue is enabled while DRIVER_OK is set.
    // Later stages would start it.
    std::set<std::uint32_t> served;
    std::size_t changes = 0;
    for (const std::uint32_t event : kWithLevel) {
        Bench bench;
        bench.clear_start();
        bench.change(event);
        bench.drain();
        for (const PassRecord& pass : bench.start().passes) {
            if (pass.event) {
                served.insert(*pass.event);
                expect_reads_behind_the_clear(pass);
            }
        }
        changes += bench.run(9).event == event ? 1U : 0U;
        bench.finish();
    }
    trigger(served.size() == 8 && changes == kWithLevel.size(),
            "passes of all eight kinds, and one for each change");
}

/// Runs to the first sweep and calls `act` right before it reads Q_HOST of queue 3.
void act_in_the_sweep(Bench& bench, const std::function<void()>& act) {
    bench.clear_start();
    bool done = false;
    bench.on_before = [&, act](const nic::Access& access) {
        if (!done && bench.cpu().served() == EVENT_TIMER && bench.cpu().sweeps() &&
            access.address == spec::queue_reg(3, REG_Q_HOST)) {
            done = true;
            act();
        }
    };
    bench.machine().run_until(10'500'000);
    bench.on_before = nullptr;
}

TEST_F(W_LOP_11, AChangeInTheSweep) {
    Bench bench;
    act_in_the_sweep(bench, [&] { bench.machine().set_host_enable(3, true); });
    const PassRecord sweep = bench.run(9);
    EXPECT_TRUE(sweep.swept);
    const auto level = place_of(sweep, spec::queue_reg(3, REG_Q_HOST), 1);
    trigger(level.has_value(), "the sweep reads Q_HOST = 1 of queue 3");
    // Only a pending read behind the level counts.
    const auto pending =
        std::find_if(sweep.accesses.begin() + static_cast<std::ptrdiff_t>(level.value_or(0)),
                     sweep.accesses.end(), [](const auto& access) {
                         return !access.write && access.address == spec::reg(REG_QUEUE_PENDING) &&
                                (access.value & 0x008) != 0;
                     });
    EXPECT_NE(pending, sweep.accesses.end()) << "bit 3 of QUEUE_PENDING is not read";
    EXPECT_EQ(bench.start().events(10, 100), Values{EVENT_QUEUE});
    EXPECT_EQ(bench.run(10).queues, 0x008U);
    bench.finish();
}

TEST_F(W_LOP_11, NeighborQuietSweep) {
    Bench bench;
    act_in_the_sweep(bench, [] {});
    trigger(bench.run(9).swept, "a sweep without a change");
    EXPECT_EQ(bench.start().events(10, 100), Values{});
    bench.finish();
}

TEST_F(W_LOP_11, NeighborLostLink) {
    Bench bench;
    bench.clear_start();
    bench.machine().lose_next(EVENT_LINK);
    bench.change(EVENT_LINK);
    bench.machine().run_until(10'500'000);
    trigger(bench.journal().losses() == 1, "the LINK event is lost");
    const PassRecord sweep = bench.run(9);
    EXPECT_TRUE(sweep.swept);
    const auto level = place_of(sweep, spec::reg(REG_LINK_STATE), 0);
    ASSERT_TRUE(level);
    const auto pending = std::find_if(sweep.accesses.begin() + static_cast<std::ptrdiff_t>(*level),
                                      sweep.accesses.end(), [](const auto& access) {
                                          return !access.write &&
                                                 access.address == spec::reg(REG_EV_PENDING) &&
                                                 (access.value & 0x80) == 0;
                                      });
    EXPECT_NE(pending, sweep.accesses.end()) << "bit 7 of EV_PENDING is not read";
    bench.finish();
}

/// The first pass behind run `last` that serves the lost event, and the sweep right
/// before it. Returns that pass.
PassRecord served_by_the_sweep(Bench& bench, std::uint32_t event, std::uint64_t last) {
    const auto& passes = bench.start().passes;
    const auto served = std::ranges::find_if(
        passes, [&](const PassRecord& pass) { return pass.run > last && pass.event == event; });
    if (served == passes.end() || served == passes.begin()) {
        ADD_FAILURE() << "the event is not served";
        return {};
    }
    EXPECT_EQ(served->pending & spec::bit(event), 0U) << "its bit is set";
    EXPECT_TRUE(std::prev(served)->swept) << "no sweep right before the service";
    if (event == EVENT_QUEUE) {
        EXPECT_EQ(served->queues, 0x1FFU);
    }
    const std::uint64_t longest = bench.suite().time().longest_loss_ns();
    EXPECT_GT(longest, 0U);
    EXPECT_LE(longest, 15'000'000U);
    return *served;
}

/// The seven events that can be lost, and QUEUE once more with its last queue.
struct Loss {
    std::uint32_t event = 0;
    std::uint32_t queue = 0;
};

std::string loss_name(const testing::TestParamInfo<Loss>& info) {
    const std::string event{spec::kEventNames.at(info.param.event)};
    return info.param.event == EVENT_QUEUE ? event + std::to_string(info.param.queue) : event;
}

class W_LOP_14 : public Row, public testing::WithParamInterface<Loss> {
  protected:
    static void change(Bench& bench) {
        if (GetParam().event == EVENT_QUEUE) {
            bench.machine().set_host_enable(GetParam().queue, true);
        } else {
            bench.change(GetParam().event);
        }
    }

    static void expect_service_by_the_sweep(Bench& bench) {
        const PassRecord served = served_by_the_sweep(bench, GetParam().event, 9);
        if (GetParam().event == EVENT_LINK) {
            EXPECT_EQ(served.written(spec::reg(REG_HOST_STATUS)), Values{0});
        }
    }
};

INSTANTIATE_TEST_SUITE_P(Event, W_LOP_14,
                         testing::Values(Loss{.event = EVENT_FATAL}, Loss{.event = EVENT_HOST},
                                         Loss{.event = EVENT_QUEUE, .queue = 0},
                                         Loss{.event = EVENT_QUEUE, .queue = 8},
                                         Loss{.event = EVENT_CTRL}, Loss{.event = EVENT_TABLE},
                                         Loss{.event = EVENT_MBOX}, Loss{.event = EVENT_LINK}),
                         loss_name);

/// S is less than one µs after power-on in these runs.
TEST_P(W_LOP_14, LostBetweenTwoSweeps) {
    Bench bench;
    bench.suite().time().limit_lost_events(true);
    bench.clear_start();
    bench.machine().run_until(10'100'000);
    bench.machine().lose_next(GetParam().event);
    change(bench);
    trigger(bench.journal().losses() == 1, "the event is lost at S + 10,100 us");
    bench.machine().run_until(30'000'000);
    expect_service_by_the_sweep(bench);
    bench.finish();
}

TEST_P(W_LOP_14, LostRightAfterTheSweepReadTheLevel) {
    Bench bench;
    bench.suite().time().limit_lost_events(true);
    bench.clear_start();
    const std::vector<std::uint32_t> level = levels_of(GetParam().event);
    std::set<std::uint32_t> left{level.begin(), level.end()};
    bool lost = false;
    bench.on_after = [&](const nic::Access& access) {
        if (lost || access.write || bench.cpu().served() != EVENT_TIMER || !bench.cpu().sweeps()) {
            return;
        }
        left.erase(access.address);
        if (left.empty()) {
            lost = true;
            bench.machine().lose_next(GetParam().event);
            change(bench);
        }
    };
    bench.machine().run_until(30'000'000);
    trigger(bench.journal().losses() == 1 && bench.journal().last_loss_ns() < 10'100'000,
            "the event is lost in the first sweep");
    expect_service_by_the_sweep(bench);
    bench.finish();
}

TEST_P(W_LOP_14, NeighborNotLost) {
    Bench bench;
    bench.clear_start();
    bench.machine().run_until(10'100'000);
    change(bench);
    trigger(bench.journal().losses() == 0 && (bench.value(spec::reg(REG_EV_PENDING)).value_or(0) &
                                              spec::bit(GetParam().event)) != 0,
            "the event is pending");
    bench.machine().run_until(15'000'000);
    const PassRecord next = bench.run(10);
    EXPECT_EQ(next.event, GetParam().event);
    EXPECT_NE(next.pending & spec::bit(GetParam().event), 0U);
    bench.finish();
}

/// One input of the sweep that changes while all others stay. `prepare` is a change that
/// is served before, for a level that goes back.
struct Input {
    std::string name;
    std::uint32_t event = 0;
    std::uint32_t address = 0;
    std::uint32_t value = 0;
    std::function<void(nic::Stimulus&)> change;
    std::function<void(nic::Stimulus&)> prepare;

    /// The name in the list of tests must not depend on addresses.
    friend void PrintTo(const Input& input, std::ostream* out) { *out << input.name; }
};

std::vector<Input> single_inputs() {
    std::vector<Input> inputs = {
        {.name = "LinkRate",
         .event = EVENT_LINK,
         .address = spec::reg(REG_LINK_RATE),
         .value = 1'000'000,
         .change = [](nic::Stimulus& device) { device.set_link(true, 1'000'000); },
         .prepare = {}},
        {.name = "LinkUp",
         .event = EVENT_LINK,
         .address = spec::reg(REG_LINK_STATE),
         .value = 1,
         .change = [](nic::Stimulus& device) { device.set_link(true, 10'000'000); },
         .prepare = [](nic::Stimulus& device) { device.set_link(false, 0); }},
        {.name = "ResetRequest",
         .event = EVENT_HOST,
         .address = spec::reg(REG_HOST_STATE),
         .value = 1,
         .change = [](nic::Stimulus& device) { device.request_reset(); },
         .prepare = {}},
        {.name = "GenerationReleased",
         .event = EVENT_TABLE,
         .address = spec::reg(REG_TBL_OLDEST),
         .value = 0,
         .change = [](nic::Stimulus& device) { device.hold_old_generation(false); },
         .prepare = [](nic::Stimulus& device) { device.hold_old_generation(true); }},
        {.name = "Queue0Disabled",
         .event = EVENT_QUEUE,
         .address = spec::queue_reg(0, REG_Q_HOST),
         .value = 0,
         .change = [](nic::Stimulus& device) { device.set_host_enable(0, false); },
         .prepare = [](nic::Stimulus& device) { device.set_host_enable(0, true); }}};
    // W-LOP-14 has queues 0 and 8.
    for (std::uint32_t queue = 1; queue <= 7; ++queue) {
        inputs.push_back(
            {.name = "Queue" + std::to_string(queue),
             .event = EVENT_QUEUE,
             .address = spec::queue_reg(queue, REG_Q_HOST),
             .value = 1,
             .change = [queue](nic::Stimulus& device) { device.set_host_enable(queue, true); },
             .prepare = {}});
    }
    return inputs;
}

std::string input_name(const testing::TestParamInfo<Input>& info) { return info.param.name; }

class W_LOP_17 : public Row, public testing::WithParamInterface<Input> {
  protected:
    /// Runs to S + 10,100 us and changes the input. Returns the number of the last run
    /// before the change.
    std::uint64_t run_to_the_change(Bench& bench, bool lost) {
        bench.suite().time().limit_lost_events(true);
        bench.clear_start();
        if (GetParam().prepare) {
            bench.machine().run_until(1'000'000);
            GetParam().prepare(bench.machine());
        }
        bench.machine().run_until(10'100'000);
        const std::uint64_t last = bench.cpu().runs();
        const bool differs = bench.value(GetParam().address) != GetParam().value;
        if (lost) {
            bench.machine().lose_next(GetParam().event);
        }
        GetParam().change(bench.machine());
        trigger(differs && bench.value(GetParam().address) == GetParam().value &&
                    bench.journal().losses() == (lost ? 1 : 0),
                lost ? "the change is lost" : "the change is not lost");
        return last;
    }
};

INSTANTIATE_TEST_SUITE_P(Input, W_LOP_17, testing::ValuesIn(single_inputs()), input_name);

TEST_P(W_LOP_17, LostBetweenTwoSweeps) {
    Bench bench;
    const std::uint64_t last = run_to_the_change(bench, true);
    bench.machine().run_until(30'000'000);
    const PassRecord served = served_by_the_sweep(bench, GetParam().event, last);
    EXPECT_EQ(served.read(GetParam().address), GetParam().value);
    bench.finish();
}

TEST_P(W_LOP_17, NeighborNotLost) {
    Bench bench;
    const std::uint64_t last = run_to_the_change(bench, false);
    bench.machine().run_until(15'000'000);
    const PassRecord next = bench.run(last + 1);
    EXPECT_EQ(next.event, GetParam().event);
    EXPECT_NE(next.pending & spec::bit(GetParam().event), 0U);
    EXPECT_EQ(next.read(GetParam().address), GetParam().value);
    bench.finish();
}

class W_LOP_14_HiddenQueue : public Row {
  protected:
    /// Queue 1 is enabled at S + 10,100 us, and queue 0 is raised in the sweep pass
    /// that follows, right behind the clear.
    static void run(Bench& bench, bool lost) {
        bench.suite().time().limit_lost_events(true);
        bench.clear_start();
        bench.machine().run_until(10'100'000);
        if (lost) {
            bench.machine().lose_next(EVENT_QUEUE);
        }
        bench.machine().set_host_enable(1, true);
        bench.on_after = [&bench, done = false](const nic::Access& access) mutable {
            if (!done && bench.machine().now_ns() > 19'000'000 && clears(access, EVENT_TIMER)) {
                done = true;
                bench.machine().raise_queue(0);
            }
        };
        bench.machine().run_until(25'000'000);
    }
};

TEST_F(W_LOP_14_HiddenQueue, AnotherQueueIsPending) {
    Bench bench;
    run(bench, true);
    trigger(bench.journal().losses() == 1 && bench.run(11).pending == 0x04,
            "queue 1 is lost and queue 0 pending");
    EXPECT_TRUE(bench.run(10).swept);
    EXPECT_EQ(bench.run(11).read(spec::reg(REG_QUEUE_PENDING)), 0x001U);
    EXPECT_EQ(bench.run(11).queues, 0x1FFU);
    bench.finish();
}

TEST_F(W_LOP_14_HiddenQueue, NeighborNotLost) {
    Bench bench;
    run(bench, false);
    trigger(bench.journal().losses() == 0, "nothing is lost");
    EXPECT_EQ(bench.run(10).queues, 0x002U);
    EXPECT_TRUE(bench.run(11).swept);
    EXPECT_EQ(bench.run(12).queues, 0x001U);
    bench.finish();
}

}  // namespace
}  // namespace directed
