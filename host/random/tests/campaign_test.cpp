#include "host/random/campaign.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "host/checks/check.hpp"
#include "host/checks/coverage.hpp"
#include "host/checks/queue_coverage.hpp"
#include "host/checks/spec.hpp"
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
    const auto hash = [](Profile profile, Scope scope = Scope::settings) {
        std::uint64_t result = 0;
        run_seed({.profile = profile, .make = with(Flaw::none, scope), .scope = scope},
                 {.seed = 17, .steps = 1'000, .identity = {}, .directory = {}},
                 [&](const SeedReport& report) {
                     EXPECT_EQ(report.state, State::pass) << report.reason;
                     result = report.hash;
                 });
        return result;
    };
    EXPECT_EQ(hash(Profile::primary), 0xE4A1B37487512F48U);
    EXPECT_EQ(hash(Profile::small), 0xA28D8572B009D03AU);
    EXPECT_EQ(hash(Profile::primary, Scope::queues), 0x19E871147B5998BFU);
    EXPECT_EQ(hash(Profile::small, Scope::queues), 0x6FD6DBA97BF03AE4U);
    EXPECT_EQ(hash(Profile::primary, Scope::coalescing), 0x63F064F246658ABU);
    EXPECT_EQ(hash(Profile::small, Scope::coalescing), 0x4E8249F9130CB28AU);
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
    for (const checks::CheckId check : checks_of(Scope::settings)) {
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

/// Everything that a set of this size needs on a card with queues, and nothing more.
SeedReport just_enough(Profile profile, Scope scope, std::uint64_t steps) {
    SeedReport report;
    report.steps = steps;
    const auto share = [&](std::uint64_t least) {
        return least == 0 ? 0 : std::max<std::uint64_t>(least * steps / kQualificationSteps, 1);
    };
    const checks::Coverage names;
    for (const auto& [name, count] : names.bins()) {
        report.bins[name] = 10;
    }
    const checks::QueueCoverage of_queues{checks::spec::numbers(profile).pairs, part_of(scope)};
    for (const auto& [name, count] : of_queues.bins()) {
        report.bins[name] = steps == kQualificationSteps && is_reachable(name) ? 10 : 0;
    }
    for (const auto& [name, count] : names.activity()) {
        report.activity[name] = share(minimum_of(name));
    }
    report.activity["resets"] = share(200);
    report.activity["forced stops"] = share(200);
    if (scope == Scope::coalescing) {
        report.activity["notifications at HALTED"] = share(100);
    }
    for (const std::string_view reason :
         {"QUEUE", "NO_BUFFER", "BUFFER_SIZE", "DISCARD", "RING_ERROR"}) {
        report.activity[std::format("drops with {}", reason)] = share(10'000);
    }
    for (const checks::CheckId check : checks_of(scope)) {
        report.judged.emplace(checks::name(check));
    }
    return report;
}

class QueueTotal : public testing::TestWithParam<Scope> {};
INSTANTIATE_TEST_SUITE_P(Each, QueueTotal, testing::Values(Scope::queues, Scope::coalescing),
                         testing::PrintToStringParamName());

TEST_P(QueueTotal, AsksForTheQualificationSet) {
    for (const Profile profile : {Profile::primary, Profile::small}) {
        const auto missing = [&](const SeedReport& one) {
            Total total{profile, GetParam()};
            total.add(one);
            return total.missing();
        };
        for (const std::uint64_t steps : {kQualificationSteps, std::uint64_t{160'000}}) {
            const SeedReport report = just_enough(profile, GetParam(), steps);
            ASSERT_EQ(missing(report), std::vector<std::string>{}) << steps;
            for (const auto& [name, count] : report.activity) {
                SeedReport less = report;
                less.activity[name] = count - (count == 0 ? 0 : 1);
                ASSERT_EQ(missing(less).size(), count == 0 ? 0 : 1) << name;
            }
            for (const auto& [name, count] : report.bins) {
                SeedReport less = report;
                less.bins[name] = 0;
                ASSERT_EQ(missing(less).size(), count == 0 ? 0 : 1) << name;
            }
        }
    }
}

/// By docs/spec/firmware.md the reconciler writes 9 of the 36 pairs. Two more come from a
/// queue that reaches HALTED in between.
TEST(Total, KnowsTheBinsThatNeedAWrongFirmware) {
    const checks::QueueCoverage names{4, 3};
    std::uint64_t unreachable = 0;
    for (const auto& [name, count] : names.bins()) {
        unreachable += is_reachable(name) ? 0 : 1;
    }
    EXPECT_EQ(unreachable, 25);
    EXPECT_FALSE(is_reachable("X-05 RUN, START"));
    EXPECT_TRUE(is_reachable("X-05 HALTED, FORCE"));
    EXPECT_TRUE(is_reachable("X-05 START without DRIVER_OK"));
}

}  // namespace
}  // namespace nic::random
