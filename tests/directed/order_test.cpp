#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <vector>

#include "bench.hpp"
#include "host/checks/spec.hpp"
#include "interface/firmware_units.h"
#include "interface/registers.h"

// W-LOP-01 and W-LOP-02: which event a pass serves.
namespace directed {
namespace {

namespace spec = nic::checks::spec;
using Events = std::vector<std::uint32_t>;

/// EV_PENDING as the runs `first` to `last` read it.
Events pending_of(const Bench& bench, std::uint64_t first, std::uint64_t last) {
    Events values;
    for (std::uint64_t run = first; run <= last; ++run) {
        values.push_back(bench.run(run).pending);
    }
    return values;
}

class W_LOP_01 : public Row {};

TEST_F(W_LOP_01, SevenEventsAtOnce) {
    Bench bench;
    bench.clear_start();
    for (const std::uint32_t event : kWithLevel) {
        bench.raise(event);
    }
    trigger(bench.value(spec::reg(REG_EV_PENDING)) == 0xDF, "EV_PENDING is 0xDF in the wait");
    bench.drain();
    EXPECT_EQ(bench.start().events(9, 100), (Events{0, 1, 2, 3, 4, 6, 7}));
    EXPECT_EQ(pending_of(bench, 9, 15), (Events{0xDF, 0xDE, 0xDC, 0xD8, 0xD0, 0xC0, 0x80}));
    EXPECT_EQ(bench.run(11).written(spec::reg(REG_QUEUE_PENDING)), Events{0x001});
    bench.finish();
}

TEST_F(W_LOP_01, NeighborHostRaisedAgain) {
    Bench bench;
    bench.clear_start();
    for (const std::uint32_t event : kWithLevel) {
        bench.raise(event);
    }
    bench.on_after = [&](const nic::Access& access) {
        if (bench.cpu().runs() == 10 && access.address == spec::reg(REG_WDOG_FEED)) {
            bench.raise(EVENT_HOST);
            trigger(true, "HOST is raised after run 10");
        }
    };
    bench.drain();
    EXPECT_EQ(bench.start().events(9, 100), (Events{0, 1, 1, 2, 3, 4, 6, 7}));
    bench.finish();
}

class W_LOP_02 : public Row {};

/// The words of LOP-01 and LOP-02, as a search.
std::uint32_t by_the_rule(std::uint32_t pending, std::uint32_t run, std::uint32_t rotated) {
    for (std::uint32_t step = 1; step <= 8; ++step) {
        const std::uint32_t event = run % 16 == 0 ? (rotated + step) % 8 : step - 1;
        if ((pending >> event) % 2 == 1) {
            return event;
        }
    }
    return 8;
}

TEST_F(W_LOP_02, UnitEveryInput) {
    for (std::uint32_t pending = 1; pending < 256; ++pending) {
        for (std::uint32_t run = 1; run <= 256; ++run) {
            for (std::uint32_t rotated = 0; rotated < 8; ++rotated) {
                ASSERT_EQ(pending_select(pending, run, rotated), by_the_rule(pending, run, rotated))
                    << "pending " << pending << " run " << run << " rotated " << rotated;
            }
        }
    }
    trigger(true, "every pending value, runs 1 to 256, every last rotating event");
}

/// The event of each run while `pending` never changes. Index 0 is run 1.
Events served_while_pending(std::uint32_t pending, std::uint32_t runs) {
    Events served;
    std::uint32_t rotated = EVENT_LINK;
    for (std::uint32_t run = 1; run <= runs; ++run) {
        served.push_back(pending_select(pending, run, rotated));
        if (run % 16 == 0) {
            rotated = served.back();
        }
    }
    return served;
}

TEST_F(W_LOP_02, UnitAllEight) {
    const Events served = served_while_pending(0xFF, 128);
    for (std::uint32_t run = 1; run <= 128; ++run) {
        EXPECT_EQ(served.at(run - 1), run % 16 == 0 ? (run / 16) - 1 : 0) << run;
    }
    trigger(true, "eight events in 128 runs");
}

TEST_F(W_LOP_02, NeighborUnitSevenEvents) {
    for (std::uint32_t missing = 0; missing < 8; ++missing) {
        const Events served = served_while_pending(0xFF & ~(1U << missing), 112);
        for (std::uint32_t event = 0; event < 8; ++event) {
            EXPECT_EQ(std::ranges::contains(served, event), event != missing)
                << "event " << event << " without " << missing;
        }
    }
    trigger(true, "seven events in 112 runs, eight cases");
}

TEST_F(W_LOP_02, NeighborUnitOneOfTableAndTimer) {
    for (std::uint32_t run = 1; run <= 32; ++run) {
        EXPECT_EQ(pending_select(1U << EVENT_TABLE, run, EVENT_LINK), EVENT_TABLE) << run;
        EXPECT_EQ(pending_select(1U << EVENT_TIMER, run, EVENT_LINK), EVENT_TIMER) << run;
    }
    trigger(true, "TABLE alone and TIMER alone");
}

TEST_F(W_LOP_02, AllEightFromPowerOn) {
    Bench bench;
    bench.keep_pending({0, 1, 2, 3, 4, 5, 6, 7});
    bench.machine().run_pass();
    for (int run = 1; run <= 128; ++run) {
        bench.machine().run_pass();
    }
    trigger(bench.run(128).pending == 0xFF, "EV_PENDING is 0xFF in run 128");
    const Events served = bench.start().events(1, 128);
    ASSERT_EQ(served.size(), 128U);
    for (std::uint32_t run = 1; run <= 128; ++run) {
        EXPECT_EQ(served.at(run - 1), run % 16 == 0 ? (run / 16) - 1 : 0) << run;
    }
    EXPECT_EQ(bench.run(48).written(spec::reg(REG_QUEUE_PENDING)), Events{0x1FF});
    bench.finish();
}

/// Runs 9 to 64 after a clear start with these events pending all the time. Returns
/// the runs that served another event than `usual`, as run and event.
Events exceptions(Bench& bench, const Events& kept, std::uint32_t usual) {
    bench.clear_start();
    for (const std::uint32_t event : kept) {
        bench.raise(event);
    }
    bench.keep_pending(kept);
    for (int run = 9; run <= 64; ++run) {
        bench.machine().run_pass();
    }
    const Events served = bench.start().events(9, 64);
    EXPECT_EQ(served.size(), 56U);
    Events found;
    for (std::uint32_t i = 0; i < served.size(); ++i) {
        if (served.at(i) != usual) {
            found.insert(found.end(), {i + 9, served.at(i)});
        }
    }
    return found;
}

TEST_F(W_LOP_02, QueueTimerAndMbox) {
    Bench bench;
    const Events others = exceptions(bench, {EVENT_QUEUE, EVENT_TIMER, EVENT_MBOX}, EVENT_QUEUE);
    trigger(bench.run(16).pending == 0x64, "EV_PENDING is 0x64 in run 16");
    // Runs 16 and 64 serve QUEUE by rotation.
    EXPECT_EQ(others, (Events{32, EVENT_TIMER, 48, EVENT_MBOX}));
    bench.finish();
}

TEST_F(W_LOP_02, NeighborQueueAndLink) {
    Bench bench;
    const Events others = exceptions(bench, {EVENT_QUEUE, EVENT_LINK}, EVENT_QUEUE);
    trigger(bench.run(16).pending == 0x84, "EV_PENDING is 0x84 in run 16");
    EXPECT_EQ(others, (Events{32, EVENT_LINK, 64, EVENT_LINK}));
    bench.finish();
}

TEST_F(W_LOP_02, NeighborOnlyQueue) {
    Bench bench;
    EXPECT_EQ(exceptions(bench, {EVENT_QUEUE}, EVENT_QUEUE), Events{});
    trigger(bench.run(16).pending == 0x04, "EV_PENDING is 0x04 in run 16");
    bench.finish();
}

TEST_F(W_LOP_02, NeighborOnlyLink) {
    Bench bench;
    EXPECT_EQ(exceptions(bench, {EVENT_LINK}, EVENT_LINK), Events{});
    trigger(bench.run(16).pending == 0x80, "EV_PENDING is 0x80 in run 16");
    bench.finish();
}

}  // namespace
}  // namespace directed
