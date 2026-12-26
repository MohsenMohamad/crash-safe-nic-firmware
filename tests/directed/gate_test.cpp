#include <gtest/gtest.h>

#include <cstdint>
#include <format>
#include <iostream>

#include "bench.hpp"
#include "host/checks/spec.hpp"
#include "interface/registers.h"

// The first sentence of the gate of stage 1. W-LOP-14 is the second one.
namespace directed {
namespace {

class GATE_01 : public Row {};

TEST_F(GATE_01, LongestWaitUnderASaturatingLoad) {
    Bench bench;
    bench.suite().journal().keep_passes(false);
    bench.keep_pending({0, 1, 2, 3, 4, 5, 6, 7});
    bench.machine().run_pass();  // the start sequence
    const std::uint64_t start_ns = bench.machine().now_ns();
    bench.machine().run_until(start_ns + 100'000'000);
    bench.on_after = nullptr;
    bench.drain();

    // Eight events in turn. 33 passes of 25.6 us are 0.85 ms, and 129 are 3.3 ms.
    const std::uint64_t every = nic::checks::spec::rotating_every();
    const std::uint64_t limit_ns = every == 4 ? 850'000 : 3'300'000;
    bool saturated = true;
    for (std::uint32_t event = 0; event < EVENT_COUNT; ++event) {
        const auto& longest = bench.suite().waits().longest(event);
        const std::uint64_t runs = event == EVENT_FATAL ? 2 : 8 * every;
        saturated = saturated && longest.runs >= runs;
        EXPECT_LE(longest.runs, runs) << nic::checks::spec::kEventNames.at(event);
        EXPECT_LE(longest.ns, limit_ns) << nic::checks::spec::kEventNames.at(event);
        std::cout << std::format("WAIT {} {} runs {} ns\n",
                                 nic::checks::spec::kEventNames.at(event), longest.runs,
                                 longest.ns);
    }
    trigger(saturated, "every event waited as long as the rotation allows");
    EXPECT_EQ(bench.journal().starts().size(), 1U);
    bench.finish();
}

}  // namespace
}  // namespace directed
