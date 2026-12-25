#include "host/random/fuzz.hpp"

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <vector>

#include "host/checks/limits.hpp"
#include "host/random/operation.hpp"
#include "host/random/player.hpp"
#include "host/random/random.hpp"
#include "host/random/tests/flaws.hpp"
#include "host/random/tests/printing.hpp"
#include "host/random/workers.hpp"
#include "interface/testbench.hpp"

namespace nic::random {
namespace {

/// Any bytes, as libFuzzer would send them.
std::vector<std::uint8_t> input(Random& random) {
    std::vector<std::uint8_t> bytes(random.below(200));
    for (std::uint8_t& byte : bytes) {
        byte = random.byte();
    }
    return bytes;
}

TEST(Fuzz, AnyInputIsLegalAndPasses) {
    Random random{8};
    std::uint64_t commands = 0;
    std::uint64_t accepted = 0;
    for (int i = 0; i < 300; ++i) {
        const auto bytes = input(random);
        const FuzzCase one = fuzz_case(bytes);
        ASSERT_TRUE(checks::may_negotiate(one.episode.beginning.features));
        if (one.episode.operations.empty()) {
            continue;
        }
        const Played played = play({.profile = one.profile, .make = with(Flaw::none)}, one.episode);
        ASSERT_EQ(played.state, State::pass) << played.reason;
        commands += played.steps;
        accepted += played.coverage.activity().at("accepted commands");
    }
    // The fuzzer starts from commands of both kinds, and not only from noise.
    EXPECT_GT(accepted, commands / 5);
    EXPECT_LT(accepted, commands * 4 / 5);
}

TEST(Fuzz, NoInputIsNoFailure) {
    fuzz(with(Flaw::none), {});
    EXPECT_TRUE(fuzz_case({}).episode.operations.empty());
}

TEST(Fuzz, EndsTheProgramAtAFailure) {
    const std::array<Work, 1> work = {[](const auto& /*send*/) {
        Random random{8};
        for (int i = 0; i < 300; ++i) {
            fuzz(with(Flaw::accepted_wrap), input(random));
        }
    }};
    const auto results = run_workers(work, 1, std::chrono::seconds{60});
    EXPECT_EQ(results.front().reason, "crash: ended by signal 6");
}

}  // namespace
}  // namespace nic::random
