#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

#include "host/checks/spec.hpp"
#include "host/explore/follower.hpp"
#include "host/explore/path.hpp"
#include "host/explore/plan.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"

namespace nic::explore {

/// Where in a pass another event has to be tried. It is every enabled event behind every
/// access, except where relevant.hpp shows that another place gives the same states.
class Openings {
  public:
    /// The plan and the follower must outlive the object.
    Openings(const Plan& plan, const checks::spec::Numbers& numbers, const Follower& follower)
        : plan_{&plan}, numbers_{numbers}, follower_{&follower} {}

    using Possible = std::function<std::vector<Event>()>;

    /// A pass begins. `every_access` turns the exceptions off.
    void begin(std::vector<Event> possible, bool every_access);
    /// Something has happened since the last access, so other events can be possible.
    void expect_others() { may_differ_ = true; }
    /// The card has done something on the queue by itself, such as fetching the chain for a frame
    /// that has just arrived. A reset or a stop right before it and one right after it differ.
    void act(std::uint32_t queue) { acted_ |= checks::spec::bit(queue); }
    /// Behind an access, before the events of the step there. Returns whether an event could
    /// have changed the access. `generation` is TBL_GEN.
    bool see(const Access& access, std::uint32_t generation, bool host_may_act);
    /// Behind an access that has more events of the step behind it.
    void skip(const Possible& possible);
    /// Behind an access, and behind the last event of the step if it was here.
    void look(const Access& access, const std::optional<Event>& last, const Possible& possible);
    /// The pass is over. `may_change` tells that the host may still change something. If the next
    /// pass begins at once, there is no time between the two, and what an event does takes a
    /// moment. So a reset or a stop there comes before it, and only an event inside this pass
    /// comes before the reset or the stop. A later event of this pass can be the one that makes
    /// the next one begin, so that the next one is not due yet does not count.
    [[nodiscard]] std::vector<Choice> take(bool may_change);

  private:
    /// For each queue: behind the last access that may depend on its events, whatever they
    /// are, and behind the last one for those that set this event bit.
    struct Until {
        std::uint16_t any = 0;
        std::uint16_t acted = 0;  ///< Behind the last act of the card there.
        std::array<std::uint16_t, EVENT_COUNT> raised{};
    };

    void forget_losses();
    /// Whether it is a change of the host that cuts in on an act of the card. Everything else
    /// waits in a queue until the card takes it.
    [[nodiscard]] bool cuts_in(const Event& event) const;
    [[nodiscard]] std::uint32_t control_queue() const { return numbers_.queues() - 1; }
    [[nodiscard]] bool is_old(const Follower::Chain& chain) const {
        return chain.generation.value_or(generation_) != generation_;
    }
    /// The event bits that it sets.
    [[nodiscard]] std::uint32_t raises(const Event& event) const;
    /// The event bits that it, or an event that it makes possible, sets.
    [[nodiscard]] std::uint32_t may_raise(const Event& event) const;
    [[nodiscard]] bool see_for(Until& until, const Access& access, const Event& event,
                               std::uint32_t possible) const;
    /// Whether the host may do something at once that touches the same thing.
    [[nodiscard]] bool meets_a_change(const Event& event) const;
    /// Whether a later access of this pass can depend on it.
    [[nodiscard]] bool matters_later(const Choice& choice, std::uint32_t may_raise) const;

    const Plan* plan_;
    checks::spec::Numbers numbers_;
    const Follower* follower_;

    bool every_access_ = false;
    bool may_differ_ = false;
    std::uint32_t acted_ = 0;  ///< The queues on which the card acted since the last access.
    std::uint16_t accesses_ = 0;
    std::uint32_t generation_ = 0;
    std::vector<Event> known_;  ///< What was possible behind the last access.
    std::vector<Until> until_;  ///< The last one is for the whole card.
    std::vector<Choice> found_;
    std::vector<std::uint32_t> may_raise_;  ///< For each one of `found_`.
};

}  // namespace nic::explore
