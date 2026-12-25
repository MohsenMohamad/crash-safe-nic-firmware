#include "host/random/player.hpp"

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "host/checks/suite.hpp"
#include "host/random/operation.hpp"
#include "host/random/tests/flaws.hpp"
#include "host/random/tests/printing.hpp"
#include "host/random/workers.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"

namespace nic::random {
namespace {

constexpr std::uint64_t kFeatures = 0x1020'0001'00CF'0020;

Operation at_start(std::uint64_t id, Action action, std::uint64_t run_ns = 0) {
    return {.id = id, .action = std::move(action), .place = {}, .run_ns = run_ns};
}
SendCommand set_pairs(std::uint8_t pairs) { return {.bytes = {4, 0, pairs, 0}}; }

Played play_with(Flaw flaw, std::vector<Operation> operations) {
    return play({.profile = Profile::small, .make = with(flaw)},
                {.beginning = {.features = kFeatures}, .operations = std::move(operations)});
}

TEST(Player, HasNoVerdictWithoutAStep) {
    const Played played = play_with(Flaw::none, {});
    EXPECT_EQ(played.state, State::error);
    EXPECT_EQ(played.reason, "no step was executed");
}

TEST(Player, HasNoVerdictIfTheEventsNeverEnd) {
    const Played played =
        play_with(Flaw::endless_event, {at_start(0, SetLink{.up = false, .rate_kbit = 0})});
    EXPECT_EQ(played.state, State::error);
    EXPECT_TRUE(played.reason.starts_with("unfinished")) << played.reason;
}

TEST(Player, HasNoVerdictAfterItsOwnMistake) {
    // The faulty record and an impossible call are both of the test bench.
    const SendCommand address{.bytes = {1, 1, 2, 0, 0, 0, 0, 1}};
    for (const Played& played :
         {play_with(Flaw::gap_in_record, {at_start(0, address)}),
          play_with(Flaw::none, {at_start(0, SetLink{.up = true, .rate_kbit = 1})})}) {
        EXPECT_EQ(played.state, State::error);
        EXPECT_TRUE(played.reason.starts_with("mistake of the test bench")) << played.reason;
        EXPECT_EQ(played.failure, Failure{});
    }
}

/// Notes when each entry of one kind comes, in accesses since the start of the operations.
class PlacedAction : public testing::TestWithParam<bool> {};
INSTANTIATE_TEST_SUITE_P(Side, PlacedAction, testing::Bool(), testing::PrintToStringParamName());

TEST_P(PlacedAction, ComesAtItsAccess) {
    std::uint64_t accesses = 0;
    std::optional<std::uint64_t> seen;
    bool begun = false;
    class Watcher final : public Observer {
      public:
        Watcher(Observer& next, std::uint64_t& accesses, std::optional<std::uint64_t>& seen,
                const bool& begun)
            : next_{&next}, accesses_{&accesses}, seen_{&seen}, begun_{&begun} {}
        void observe(const Observation& entry) noexcept override {
            if (*begun_ && (entry.kind == Observed::read || entry.kind == Observed::write)) {
                ++*accesses_;
            }
            if (*begun_ && entry.kind == Observed::config_read && !*seen_) {
                *seen_ = *accesses_;
            }
            next_->observe(entry);
        }

      private:
        Observer* next_;
        std::uint64_t* accesses_;
        std::optional<std::uint64_t>* seen_;
        const bool* begun_;
    };
    std::unique_ptr<Watcher> watcher;
    const Card card{.profile = Profile::small,
                    .make = [&](Profile profile, const PowerOn& options, Observer& observer,
                                Scheduler& scheduler) {
                        watcher = std::make_unique<Watcher>(observer, accesses, seen, begun);
                        return make_stand_in(profile, options, *watcher, scheduler, Flaw::none);
                    }};
    std::vector<Operation> operations = {at_start(0, set_pairs(1)),
                                         at_start(1, ReadConfig{}, 10'000)};
    operations.back().place = {.access = 7, .after = GetParam()};
    std::size_t next = 0;
    const Played played =
        play(card, {.features = kFeatures}, [&](const checks::Suite&) -> std::optional<Operation> {
            begun = true;
            return next == operations.size() ? std::nullopt : std::optional{operations[next++]};
        });
    EXPECT_EQ(played.state, State::pass) << played.reason;
    EXPECT_EQ(seen.value_or(0), GetParam() ? 7 : 6);
}

TEST(Player, KeepsAnActionWhoseAccessNeverComes) {
    std::vector<Operation> operations = {at_start(0, set_pairs(2), 1'000)};
    operations.front().place = {.access = 1'000'000, .after = false};
    const Played played = play_with(Flaw::none, operations);
    EXPECT_EQ(played.state, State::pass) << played.reason;
    EXPECT_EQ(played.coverage.activity().at("accepted commands"), 1);
}

TEST(Player, WaitsForTheSlotAndReleasesAHeldGeneration) {
    // The second command waits for the first one, which waits for the held generation.
    const Played played = play_with(
        Flaw::none,
        {at_start(0, SendFrame{.bytes = ByteString(60, 1), .delay_ns = 0, .classify_ns = 4'000},
                  100),
         at_start(1, HoldGeneration{.on = true}), at_start(2, set_pairs(1)),
         at_start(3, set_pairs(2)), at_start(4, set_pairs(1))});
    EXPECT_EQ(played.state, State::pass) << played.reason;
    EXPECT_EQ(played.coverage.activity().at("accepted commands"), 3);
}

TEST(Player, GivesTheSameHashForTheSameRecordOnly) {
    const std::vector<Operation> operations = {at_start(0, set_pairs(1))};
    const std::uint64_t hash = play_with(Flaw::none, operations).hash;
    EXPECT_EQ(play_with(Flaw::none, operations).hash, hash);
    EXPECT_NE(play_with(Flaw::none, {at_start(0, set_pairs(2))}).hash, hash);
    EXPECT_NE(play_with(Flaw::none, {at_start(0, set_pairs(1), 5'000)}).hash, hash);
}

TEST(Player, EndsTheProgramAfterAnExceptionOfTheCard) {
    const Card card{
        .profile = Profile::small,
        .make = [](Profile, const PowerOn&, Observer&, Scheduler&) -> std::unique_ptr<Machine> {
            throw std::out_of_range{"expected in this test"};
        }};
    const std::array<Work, 1> work = {[&](const auto& /*send*/) { (void)play(card, Episode{}); }};
    const auto results = run_workers(work, 1, std::chrono::seconds{60});
    EXPECT_EQ(results.front().reason, "crash: ended by signal 6");
}

TEST(Signature, LeavesOutWhatChangesFromRunToRun) {
    const auto field = [](std::string text) {
        return signature({.check = "C", .rule = "R", .field = std::move(text)}).field;
    };
    EXPECT_EQ(field("event served in run 15"), field("event served in run 7"));
    EXPECT_EQ(field("frame 3, hash 0x12ab"), field("frame 40, hash 0x9"));
    EXPECT_NE(field("write to 0x0010"), field("write to 0x0014"));
    EXPECT_NE(field("hash of TCPv4"), field("hash of TCPv6"));
}

}  // namespace
}  // namespace nic::random
