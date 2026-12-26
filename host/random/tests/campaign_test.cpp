#include "host/random/campaign.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "host/checks/check.hpp"
#include "host/checks/coverage.hpp"
#include "host/checks/suite.hpp"
#include "host/random/generator.hpp"
#include "host/random/player.hpp"
#include "host/random/tests/flaws.hpp"
#include "host/random/tests/printing.hpp"
#include "interface/testbench.hpp"

namespace nic::random {
namespace {

/// The same numbers with every compiler, and with and without the sanitizers. A change of
/// the generator, the stand-in or the record changes them.
TEST(Seed17, HasTheSameRecordInEveryBuild) {
    const auto hash = [](Profile profile) {
        std::uint64_t result = 0;
        run_seed({.profile = profile, .make = with(Flaw::none)},
                 {.seed = 17, .steps = 1'000, .identity = {}, .directory = {}},
                 [&](const SeedReport& report) {
                     EXPECT_EQ(report.state, State::pass) << report.reason;
                     result = report.hash;
                 });
        return result;
    };
    const bool fourth = checks::spec::rotating_every() == 4;
    EXPECT_EQ(hash(Profile::primary), fourth ? 0xE4A1B37487512F48U : 0xA4E374412AABE00FU);
    EXPECT_EQ(hash(Profile::small), fourth ? 0xA28D8572B009D03AU : 0xDC32F3335E7E4BD3U);
}

TEST(SeedReport, ComesBackFromItsTextAndTheLastCompleteOneCounts) {
    SeedReport first;
    first.state = State::fail;
    first.reason = "CHECK a | b";
    SeedReport second;
    second.state = State::pass;
    second.traits = "0% illegal";
    second.steps = 5;
    second.episodes = 2;
    second.hash = ~std::uint64_t{0};
    second.bins = {{"X-01 a, b", 3}};
    second.activity = {{"drops with LINK", 4}};
    second.judged = {"CHK-BANK"};
    const std::string text = to_text(first) + to_text(second);
    EXPECT_EQ(parse_report(text), second);
    EXPECT_EQ(parse_report(text.substr(0, text.size() - 2)), first);
    EXPECT_FALSE(parse_report(to_text(first).substr(0, 20)));
}

/// The numbers of docs/verification/plan.md are here a second time, because the counts of
/// other processes cannot go into checks::Coverage.
TEST(Total, HasTheMinimumsOfTheChecks) {
    checks::Coverage coverage;
    Generator generator{131, Profile::small};
    const Played played =
        play({.profile = Profile::small, .make = with(Flaw::none)}, generator.begin(),
             [&](const checks::Suite& state) {
                 static int left = 300;
                 return left-- == 0 ? std::nullopt : std::optional{generator.next(state)};
             });
    ASSERT_EQ(played.state, State::pass) << played.reason;
    coverage.add(played.coverage);
    // Doubled until every minimum was passed, each at another time.
    for (int i = 0; i < 20; ++i) {
        std::vector<std::string> missing;
        for (const auto& [name, count] : coverage.activity()) {
            if (count < minimum_of(name)) {
                missing.push_back(name);
            }
        }
        std::vector<std::string> expected = coverage.below_minimum();
        std::ranges::sort(expected);
        ASSERT_EQ(missing, expected);
        const checks::Coverage half = coverage;
        coverage.add(half);
    }
}

TEST(Total, AsksForEachBinAndEachCheck) {
    SeedReport report;
    report.steps = 1;
    const checks::Coverage names;
    for (const auto& [name, count] : names.bins()) {
        report.bins[name] = 10;
    }
    for (const auto& [name, count] : names.activity()) {
        report.activity[name] = minimum_of(name);
    }
    for (const checks::CheckId check : kChecks) {
        report.judged.emplace(checks::name(check));
    }
    const auto missing = [](const SeedReport& one) {
        Total total;
        total.add(one);
        return total.missing();
    };
    EXPECT_EQ(missing(report), std::vector<std::string>{});
    for (const auto& [name, count] : names.bins()) {
        SeedReport less = report;
        less.bins[name] = 9;
        EXPECT_EQ(missing(less), std::vector{name + ": 9 of 10"});
    }
    for (const std::string& check : report.judged) {
        SeedReport less = report;
        less.judged.erase(check);
        EXPECT_EQ(missing(less), std::vector{check + " never had anything to judge"});
    }
}

}  // namespace
}  // namespace nic::random
