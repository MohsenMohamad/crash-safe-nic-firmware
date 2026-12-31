#include "host/random/shrink.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ostream>
#include <string>
#include <variant>
#include <vector>

#include "host/checks/suite.hpp"
#include "host/random/campaign.hpp"
#include "host/random/generator.hpp"
#include "host/random/operation.hpp"
#include "host/random/player.hpp"
#include "host/random/replay.hpp"
#include "host/random/tests/flaws.hpp"
#include "host/random/tests/printing.hpp"
#include "interface/testbench.hpp"

namespace nic::random {
namespace {

struct ShrinkCase {
    std::string flaw;
    Profile profile = Profile::small;
    std::uint64_t seed = 0;      ///< Shows the flaw within a few episodes.
    std::size_t operations = 0;  ///< No fewer can show it.
    bool decision = false;       ///< One of them has to come inside a pass.
    Scope scope = Scope::settings;
};
void PrintTo(const ShrinkCase& value, std::ostream* out) {
    *out << value.flaw << "_" << name(value.profile);
}

struct Found {
    Episode episode;
    Played played;
};
/// The last episode, if none of them fails.
Found find_failure(const Card& card, std::uint64_t seed) {
    constexpr int kEpisodes = 40;
    Generator generator{seed, card.profile, card.scope};
    Found found;
    for (int i = 0; i < kEpisodes; ++i) {
        Episode episode{.beginning = generator.begin(), .operations = {}};
        const Played played = play(
            card, episode.beginning,
            [&](const checks::Suite& state) {
                return episode.operations.size() == generator.length()
                           ? std::nullopt
                           : std::optional{generator.next(state)};
            },
            [&](const Operation& operation) { episode.operations.push_back(operation); });
        found = {.episode = std::move(episode), .played = played};
        if (played.state != State::pass) {
            break;
        }
    }
    return found;
}

class Shrink : public testing::TestWithParam<ShrinkCase> {};
INSTANTIATE_TEST_SUITE_P(
    Each, Shrink,
    testing::Values(
        ShrinkCase{.flaw = "ignored_vlan", .seed = 257, .operations = 1},
        ShrinkCase{
            .flaw = "accepted_wrap", .profile = Profile::primary, .seed = 53, .operations = 1},
        // An overflow and, any number of operations later, a list that fits.
        ShrinkCase{.flaw = "sticky_overflow", .seed = 131, .operations = 2},
        ShrinkCase{.flaw = "early_completion", .seed = 17, .operations = 2},
        // Seen in a run that does not rotate.
        ShrinkCase{.flaw = "forgotten_command", .seed = 5, .operations = 2},
        // Seen only by a read between the first write of a transaction and its commit.
        ShrinkCase{.flaw = "shown_shadow", .seed = 97, .operations = 2, .decision = true},
        ShrinkCase{.flaw = "short_length", .seed = 17, .operations = 2, .scope = Scope::queues},
        ShrinkCase{
            .flaw = "accepted_indirect", .seed = 53, .operations = 1, .scope = Scope::queues},
        ShrinkCase{.flaw = "loud", .seed = 31, .operations = 2, .scope = Scope::queues},
        // The number of the stuck chain follows when chains in front of it are removed.
        ShrinkCase{.flaw = "no_force",
                   .profile = Profile::primary,
                   .seed = 131,
                   .operations = 3,
                   .scope = Scope::queues},
        // The shutdown stops the queue.
        ShrinkCase{.flaw = "silent_halt", .seed = 17, .operations = 1, .scope = Scope::coalescing},
        // A chain that waits under one setting, and another setting.
        ShrinkCase{
            .flaw = "stale_setting", .seed = 53, .operations = 3, .scope = Scope::coalescing},
        ShrinkCase{
            .flaw = "silent_timer", .seed = 17, .operations = 3, .scope = Scope::coalescing}),
    testing::PrintToStringParamName());

TEST_P(Shrink, KeepsTheFailureInAFewOperations) {
    const auto* const flaw =
        std::ranges::find(kFlaws, GetParam().flaw, &std::pair<std::string_view, Flaw>::first);
    const Card card{.profile = GetParam().profile,
                    .make = with(flaw->second, GetParam().scope),
                    .scope = GetParam().scope};
    const auto found = find_failure(card, GetParam().seed);
    ASSERT_EQ(found.played.state, State::fail) << found.played.reason;

    const Shrunk shrunk = shrink(card, found.episode, found.played, 2'000);
    EXPECT_LE(shrunk.runs, 2'000);
    EXPECT_EQ(signature(shrunk.played.failure), signature(found.played.failure));
    const auto& operations = shrunk.episode.operations;
    EXPECT_GE(operations.size(), GetParam().operations);
    EXPECT_LE(operations.size(), GetParam().operations + 1);
    if (GetParam().decision) {
        Episode without = shrunk.episode;
        for (Operation& operation : without.operations) {
            operation.place.reset();
        }
        EXPECT_EQ(play(card, without).state, State::pass);
    }

    // The result is a replay file that shows the same.
    const Replay replay{.identity = {.commit = "a", .build = "b"},
                        .profile = card.profile,
                        .seed = GetParam().seed,
                        .scope = card.scope,
                        .episodes = {{.episode = shrunk.episode,
                                      .steps = shrunk.played.steps,
                                      .hash = shrunk.played.hash}},
                        .ending = Ending::fail,
                        .failure = shrunk.played.failure};
    const auto read = parse_replay(to_text(replay));
    ASSERT_TRUE(read) << read.error();
    const SeedReport again = rerun(card, *read, true);
    EXPECT_EQ(again.state, State::fail) << again.reason;
    // Nothing is wrong with the operations themselves.
    const Card correct{
        .profile = card.profile, .make = with(Flaw::none, card.scope), .scope = card.scope};
    const SeedReport repaired = rerun(correct, *read, false);
    EXPECT_EQ(repaired.state, State::pass) << repaired.reason;
}

TEST(Shrink, StopsAtItsLimit) {
    const Card card{.profile = Profile::small, .make = with(Flaw::ignored_vlan)};
    const auto found = find_failure(card, 257);
    ASSERT_EQ(found.played.state, State::fail);
    const Shrunk shrunk = shrink(card, found.episode, found.played, 3);
    EXPECT_EQ(shrunk.runs, 3);
    // Whatever is there by then still fails.
    EXPECT_EQ(signature(play(card, shrunk.episode).failure), signature(found.played.failure));
}

}  // namespace
}  // namespace nic::random
