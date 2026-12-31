#include "host/checks/reachability.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <ranges>
#include <string>
#include <utility>
#include <vector>

namespace nic::checks {

StateGraph::State StateGraph::add(const Facts& facts) {
    facts_.push_back(facts);
    return static_cast<State>(facts_.size() - 1);
}

void StateGraph::connect(State from, State to, std::uint64_t done) {
    steps_.push_back({.from = from, .to = to, .done = done});
}

/// Counting sort, so that millions of steps take no longer than reading them twice.
StateGraph::Index StateGraph::sorted(State Step::* by) const {
    Index index{.first = std::vector<std::size_t>(facts_.size() + 1),
                .steps = std::vector<Step>(steps_.size())};
    for (const Step& step : steps_) {
        ++index.first[step.*by + 1];
    }
    for (std::size_t i = 1; i < index.first.size(); ++i) {
        index.first[i] += index.first[i - 1];
    }
    std::vector<std::size_t> place = index.first;
    for (const Step& step : steps_) {
        index.steps[place[step.*by]++] = step;
    }
    return index;
}

bool StateGraph::reaches(Goal goal, State state) const {
    return goal == Goal::as_wanted ? facts_[state].as_wanted : !facts_[state].command_waits;
}

/// A state from which no way leads to the goal: one that a search backwards does not find.
std::optional<StateGraph::Trap> StateGraph::dead_end(Goal goal) const {
    const Index backward = sorted(&Step::to);
    std::vector<bool> found(facts_.size());
    std::vector<State> open;
    for (State state = 0; state < facts_.size(); ++state) {
        if (reaches(goal, state)) {
            found[state] = true;
            open.push_back(state);
        }
    }
    while (!open.empty()) {
        const State state = open.back();
        open.pop_back();
        for (std::size_t i = backward.first[state]; i < backward.first[state + 1]; ++i) {
            const State before = backward.steps[i].from;
            if (!found[before]) {
                found[before] = true;
                open.push_back(before);
            }
        }
    }
    const auto lost = std::ranges::find(found, false);
    if (lost == found.end()) {
        return std::nullopt;
    }
    return Trap{.goal = goal, .cycle = false, .states = {static_cast<State>(lost - found.begin())}};
}

/// The strongly connected components of the states without the goal, by Tarjan, without
/// recursion.
class StateGraph::Cycles {
  public:
    Cycles(const StateGraph& graph, const Index& forward, Goal goal)
        : graph_{&graph},
          forward_{&forward},
          goal_{goal},
          order_(graph.facts_.size(), kNone),
          lowest_(graph.facts_.size(), kNone),
          component_(graph.facts_.size(), kNone) {}

    /// The first component in which the card can stay.
    std::optional<Trap> first_trap() {
        for (State start = 0; start < order_.size(); ++start) {
            if (order_[start] == kNone && !graph_->reaches(goal_, start)) {
                enter(start);
                while (!visits_.empty()) {
                    go_on();
                }
            }
        }
        return std::move(first_);
    }

  private:
    static constexpr std::uint32_t kNone = ~std::uint32_t{0};
    struct Visit {
        State state = 0;
        std::size_t next = 0;
    };

    void enter(State state) {
        order_[state] = lowest_[state] = count_++;
        stack_.push_back(state);
        visits_.push_back({.state = state, .next = forward_->first[state]});
    }

    /// One step of the state that is visited, or its end.
    void go_on() {
        Visit& visit = visits_.back();
        const State state = visit.state;
        if (visit.next == forward_->first[state + 1]) {
            leave(state);
            return;
        }
        const State to = forward_->steps[visit.next++].to;
        if (graph_->reaches(goal_, to)) {
            return;
        }
        if (order_[to] == kNone) {
            enter(to);
        } else if (component_[to] == kNone) {
            lowest_[state] = std::min(lowest_[state], order_[to]);
        }
    }

    void leave(State state) {
        visits_.pop_back();
        if (!visits_.empty()) {
            std::uint32_t& above = lowest_[visits_.back().state];
            above = std::min(above, lowest_[state]);
        }
        if (lowest_[state] == order_[state]) {
            close(state);
        }
    }

    void close(State root) {
        const auto begin = std::ranges::find(stack_.rbegin(), stack_.rend(), root).base() - 1;
        std::vector<State> states(begin, stack_.end());
        stack_.erase(begin, stack_.end());
        for (const State state : states) {
            component_[state] = components_;
        }
        ++components_;
        if (may_stay(states)) {
            std::ranges::sort(states);
            if (!first_ || states.front() < first_->states.front()) {
                first_ = Trap{.goal = goal_, .cycle = true, .states = std::move(states)};
            }
        }
    }

    /// Whether the card can stay in this component although every duty that stays open is
    /// done at some time: each duty is closed in one of the states, or a step inside does
    /// it. If the component fails here, every part of it fails too.
    [[nodiscard]] bool may_stay(const std::vector<State>& states) const {
        std::uint64_t always_open = ~std::uint64_t{0};
        std::uint64_t done = 0;
        bool has_step = false;
        for (const State state : states) {
            always_open &= graph_->facts_[state].open;
            for (std::size_t i = forward_->first[state]; i < forward_->first[state + 1]; ++i) {
                const Step& step = forward_->steps[i];
                if (component_[step.to] == component_[state]) {
                    has_step = true;
                    done |= step.done;
                }
            }
        }
        return has_step && (always_open & ~done) == 0;
    }

    const StateGraph* graph_;
    const Index* forward_;
    Goal goal_;
    std::vector<std::uint32_t> order_;
    std::vector<std::uint32_t> lowest_;
    std::vector<std::uint32_t> component_;
    std::vector<State> stack_;
    std::vector<Visit> visits_;
    std::uint32_t count_ = 0;
    std::uint32_t components_ = 0;
    std::optional<Trap> first_;
};

std::optional<StateGraph::Trap> StateGraph::cycle(Goal goal, const Index& forward) const {
    return Cycles{*this, forward, goal}.first_trap();
}

std::optional<StateGraph::Trap> StateGraph::trap() const {
    const Index forward = sorted(&Step::from);
    for (const Goal goal : {Goal::as_wanted, Goal::no_command}) {
        if (auto found = dead_end(goal)) {
            return found;
        }
        if (auto found = cycle(goal, forward)) {
            return found;
        }
    }
    return std::nullopt;
}

std::string to_string(const StateGraph::Trap& trap) {
    constexpr std::size_t kNamed = 8;
    std::string states;
    for (const auto state : trap.states | std::views::take(kNamed)) {
        states += std::format("{}{}", states.empty() ? "" : ", ", state);
    }
    if (trap.states.size() > kNamed) {
        states += std::format(" and {} more", trap.states.size() - kNamed);
    }
    return std::format("INV-3 | expected {} | actual {} {}",
                       trap.goal == StateGraph::Goal::as_wanted ? "the state that the host wants"
                                                                : "the end of a command",
                       trap.cycle ? "a cycle without it through state" : "no way to it from state",
                       states);
}

}  // namespace nic::checks
