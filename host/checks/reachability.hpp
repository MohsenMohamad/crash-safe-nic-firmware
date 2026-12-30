#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

/// INV-3 of docs/verification/plan.md (CHK-REACH), on the graph that the explorer has built.
namespace nic::checks {

class StateGraph {
  public:
    /// In the order of `add`, from 0 on.
    using State = std::uint32_t;
    struct Facts {
        bool as_wanted = false;      ///< Invariants::is_as_wanted
        bool command_waits = false;  ///< Invariants::command_waits
        /// Bit `i` is set if duty `i` is open here: something that happens at some time
        /// without the host, if it stays open. A pass while an event is pending, the end of a
        /// running deadline, the end of an operation.
        std::uint64_t open = 0;
    };

    State add(const Facts& facts);
    /// The card gets from one state to the other without a change by the host and without an
    /// injected fault. `done` has the bits of the duties that this step does.
    void connect(State from, State to, std::uint64_t done);

    [[nodiscard]] std::size_t states() const { return facts_.size(); }
    [[nodiscard]] std::size_t steps() const { return steps_.size(); }

    enum class Goal : std::uint8_t { as_wanted, no_command };
    struct Trap {
        Goal goal = Goal::as_wanted;
        /// The card can go round in these states for ever. Without it no way from the first of
        /// them leads to the goal.
        bool cycle = false;
        std::vector<State> states;  ///< The lowest number first.
    };
    /// The first trap, for each goal and state. Nothing if INV-3 holds.
    [[nodiscard]] std::optional<Trap> trap() const;

  private:
    struct Step {
        State from = 0;
        State to = 0;
        std::uint64_t done = 0;
    };
    /// The steps by the state at one of their ends.
    struct Index {
        std::vector<std::size_t> first;
        std::vector<Step> steps;
    };
    class Cycles;
    [[nodiscard]] Index sorted(State Step::* by) const;
    [[nodiscard]] bool reaches(Goal goal, State state) const;
    [[nodiscard]] std::optional<Trap> dead_end(Goal goal) const;
    [[nodiscard]] std::optional<Trap> cycle(Goal goal, const Index& forward) const;

    std::vector<Facts> facts_;
    std::vector<Step> steps_;
};

[[nodiscard]] std::string to_string(const StateGraph::Trap& trap);

}  // namespace nic::checks
