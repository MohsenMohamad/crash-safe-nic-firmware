#include "host/checks/reachability.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

// INV-3 on small graphs that are written by hand, and on random ones against a slow answer.
namespace {

using nic::checks::StateGraph;
using State = StateGraph::State;
using Goal = StateGraph::Goal;

struct Step {
    State from;
    State to;
    std::uint64_t done = 0;
};
/// State 0 is as wanted. The others are not, and have these open duties.
StateGraph graph(const std::vector<std::uint64_t>& open, const std::vector<Step>& steps) {
    StateGraph graph;
    graph.add({.as_wanted = true});
    for (const std::uint64_t each : open) {
        graph.add({.as_wanted = false, .command_waits = false, .open = each});
    }
    for (const Step& step : steps) {
        graph.connect(step.from, step.to, step.done);
    }
    return graph;
}
/// `none`, or the kind and the states.
std::string trap(const StateGraph& graph) {
    const auto found = graph.trap();
    if (!found) {
        return "none";
    }
    std::string text = found->cycle ? "cycle" : "dead end";
    for (const State state : found->states) {
        text += " " + std::to_string(state);
    }
    return text;
}

TEST(StateGraph, EveryStateComesToTheGoal) {
    EXPECT_EQ(trap(StateGraph{}), "none");
    EXPECT_EQ(trap(graph({0, 0}, {{2, 1}, {1, 0}})), "none");
    // Behind the goal the card may go on.
    EXPECT_EQ(trap(graph({0}, {{0, 1}, {1, 0}})), "none");
}

TEST(StateGraph, ADeadEnd) {
    EXPECT_EQ(trap(graph({0}, {})), "dead end 1");
    EXPECT_EQ(trap(graph({0, 0, 0}, {{1, 0}, {1, 2}, {2, 3}})), "dead end 2");
    EXPECT_EQ(trap(graph({0, 0}, {{1, 2}, {2, 1}})), "dead end 1");
}

TEST(StateGraph, ACycleWithAWayOut) {
    // Nothing forces the card to leave.
    EXPECT_EQ(trap(graph({0, 0}, {{1, 2}, {2, 1}, {2, 0}})), "cycle 1 2");
    EXPECT_EQ(trap(graph({0}, {{1, 1}, {1, 0}})), "cycle 1");
    // Duty 0 stays open in both states, and only the step to the goal does it.
    EXPECT_EQ(trap(graph({1, 1}, {{1, 2}, {2, 1}, {2, 0, 1}})), "none");
    // It is closed in state 2, so it need not be done.
    EXPECT_EQ(trap(graph({1, 0}, {{1, 2}, {2, 1}, {1, 0, 1}})), "cycle 1 2");
    // A step inside does it, again and again.
    EXPECT_EQ(trap(graph({1, 1}, {{1, 2, 1}, {2, 1}, {2, 0, 1}})), "cycle 1 2");
    // Two duties, of which one is done inside and the other one leads out.
    EXPECT_EQ(trap(graph({3, 3}, {{1, 2, 1}, {2, 1}, {2, 0, 2}})), "none");
    EXPECT_EQ(trap(graph({std::uint64_t{1} << 63U}, {{1, 1}, {1, 0, std::uint64_t{1} << 63U}})),
              "none");
}

TEST(StateGraph, TheGoalCutsACycle) {
    EXPECT_EQ(trap(graph({0, 0}, {{1, 2}, {2, 0}, {0, 1}})), "none");
}

TEST(StateGraph, ACommandHasAGoalOfItsOwn) {
    StateGraph graph;
    graph.add({.as_wanted = true, .command_waits = false});
    graph.add({.as_wanted = true, .command_waits = true});
    graph.connect(1, 1, 0);
    const auto found = graph.trap();
    ASSERT_TRUE(found);
    EXPECT_EQ(found->goal, Goal::no_command);
    EXPECT_FALSE(found->cycle);
    EXPECT_EQ(to_string(*found),
              "INV-3 | expected the end of a command | actual no way to it from state 1");
    graph.connect(1, 0, 0);
    const auto cycle = graph.trap();
    ASSERT_TRUE(cycle);
    EXPECT_EQ(to_string(*cycle),
              "INV-3 | expected the end of a command | actual a cycle without it through state 1");
}

TEST(StateGraph, ALongWayNeedsNoStack) {
    constexpr State kStates = 1'000'000;
    StateGraph graph;
    graph.add({.as_wanted = true});
    for (State state = 1; state < kStates; ++state) {
        graph.add({});
        graph.connect(state, state - 1, 0);
    }
    EXPECT_FALSE(graph.trap());
    graph.connect(1, kStates - 1, 0);
    const auto found = graph.trap();
    ASSERT_TRUE(found);
    EXPECT_EQ(found->states.size(), kStates - 1);
    EXPECT_TRUE(to_string(*found).ends_with("1, 2, 3, 4, 5, 6, 7, 8 and 999991 more"));
}

/// The same question, answered by trying each set of states in which the card could stay.
class SlowAnswer {
  public:
    SlowAnswer(std::vector<std::uint64_t> open, std::vector<Step> steps)
        : open_{std::move(open)}, steps_{std::move(steps)} {}

    [[nodiscard]] bool holds() const {
        const std::uint32_t all = (2U << open_.size()) - 1;
        for (State state = 1; state <= open_.size(); ++state) {
            if ((reach(state, all) & 1U) == 0) {
                return false;
            }
        }
        for (std::uint32_t inside = 2; inside <= all; inside += 2) {
            if (may_stay(inside)) {
                return false;
            }
        }
        return true;
    }

  private:
    [[nodiscard]] static bool has(std::uint32_t set, State state) {
        return (set >> state & 1U) != 0;
    }
    /// The states that `from` reaches without leaving the set, itself included.
    [[nodiscard]] std::uint32_t reach(State from, std::uint32_t inside) const {
        std::uint32_t reached = 1U << from;
        for (std::size_t round = 0; round <= open_.size(); ++round) {
            for (const Step& step : steps_) {
                if (has(reached, step.from) && has(inside, step.to)) {
                    reached |= 1U << step.to;
                }
            }
        }
        return reached;
    }
    /// Each state reaches each other one, there is a step, and no duty waits for ever.
    [[nodiscard]] bool may_stay(std::uint32_t inside) const {
        std::uint64_t always = ~std::uint64_t{0};
        for (State state = 1; state <= open_.size(); ++state) {
            if (has(inside, state)) {
                always &= open_[state - 1];
                if (reach(state, inside) != inside) {
                    return false;
                }
            }
        }
        std::uint64_t done = 0;
        bool moves = false;
        for (const Step& step : steps_) {
            if (has(inside, step.from) && has(inside, step.to)) {
                done |= step.done;
                moves = true;
            }
        }
        return moves && (always & ~done) == 0;
    }

    std::vector<std::uint64_t> open_;
    std::vector<Step> steps_;
};

class RandomGraphs : public testing::TestWithParam<std::uint64_t> {};
INSTANTIATE_TEST_SUITE_P(Seeds, RandomGraphs, testing::Range(std::uint64_t{1}, std::uint64_t{5}));

TEST_P(RandomGraphs, AgreeWithTheSlowAnswer) {
    std::mt19937_64 random{GetParam()};
    const auto any = [&random](std::uint64_t below) { return random() % below; };
    std::uint32_t right = 0;
    constexpr std::uint32_t kGraphs = 1'000;
    for (std::uint32_t round = 0; round < kGraphs; ++round) {
        const auto states = static_cast<State>(2 + any(5));
        std::vector<std::uint64_t> open(states - 1);
        for (auto& each : open) {
            each = any(4) == 0 ? any(4) : 3;
        }
        std::vector<Step> steps;
        for (State from = 1; from < states; ++from) {
            // Most states have a step that does a duty and leads on.
            for (std::uint64_t i = any(3) == 0 ? 0 : 1; i < 3; ++i) {
                const auto to = static_cast<State>(any(from + 1) + (any(4) == 0 ? 1 : 0));
                steps.push_back({.from = from, .to = std::min(to, states - 1), .done = any(4)});
            }
        }
        const bool expected = SlowAnswer{open, steps}.holds();
        right += expected ? 1 : 0;
        ASSERT_EQ(!graph(open, steps).trap(), expected) << "graph " << round;
    }
    EXPECT_GT(right, kGraphs / 10);
    EXPECT_LT(right, kGraphs * 9 / 10);
}

}  // namespace
