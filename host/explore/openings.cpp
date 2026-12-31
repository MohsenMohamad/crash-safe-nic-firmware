#include "host/explore/openings.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <utility>
#include <vector>

#include "host/checks/spec.hpp"
#include "host/explore/follower.hpp"
#include "host/explore/path.hpp"
#include "host/explore/plan.hpp"
#include "host/explore/relevant.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"

namespace nic::explore {
namespace {

namespace spec = checks::spec;
using Kind = Event::Kind;

constexpr std::uint32_t kQueue = spec::bit(EVENT_QUEUE);
constexpr std::uint32_t kControl = spec::bit(EVENT_CTRL);
constexpr std::uint32_t kTable = spec::bit(EVENT_TABLE);
constexpr std::uint32_t kHost = spec::bit(EVENT_HOST);

/// The event bits that it sets.
std::uint32_t raised_by(const HostChange& change) {
    switch (change.kind) {
        case HostChange::Kind::command:
            return 0;
        case HostChange::Kind::reset:
            return kHost;
        case HostChange::Kind::start:
            return kHost | kQueue;
        case HostChange::Kind::stop:
        case HostChange::Kind::enable:
            return kQueue;
    }
    return spec::kAllEvents;
}

}  // namespace

void Openings::begin(std::vector<Event> possible, bool every_access) {
    every_access_ = every_access;
    may_differ_ = false;
    acted_ = 0;
    accesses_ = 0;
    known_ = std::move(possible);
    until_.assign(numbers_.queues() + 1, {});
    found_.clear();
    may_raise_.clear();
}

bool Openings::see(const Access& access, std::uint32_t generation, bool host_may_act) {
    ++accesses_;
    generation_ = generation;
    for (const std::uint32_t queue : spec::SetBits{acted_}) {
        until_.at(queue).acted = accesses_;
        until_.back().acted = accesses_;
    }
    if (concerns_only_the_firmware(access)) {
        return every_access_;
    }
    bool relevant = every_access_;
    for (std::uint32_t queue = 0; queue < numbers_.queues(); ++queue) {
        if (queue != control_queue() && !std::ranges::contains(plan_->queues, queue)) {
            continue;
        }
        const Event index{.kind = Kind::finish,
                          .queue = static_cast<std::uint8_t>(queue),
                          .what = std::to_underlying(DmaStep::index)};
        const std::uint32_t possible = may_raise(index) | (host_may_act ? kQueue : 0);
        relevant |= see_for(until_[queue], access, index, possible);
    }
    const Event driver{.kind = Kind::change, .queue = Event::kWholeCard};
    relevant |= see_for(until_.back(), access, driver, host_may_act ? kHost | kQueue : 0);
    return relevant;
}

bool Openings::see_for(Until& until, const Access& access, const Event& event,
                       std::uint32_t possible) const {
    bool relevant = depend(access, event, 0, numbers_);
    if (relevant) {
        until.any = accesses_;
    }
    for (const std::uint32_t raised : {EVENT_HOST, EVENT_QUEUE, EVENT_CTRL, EVENT_TABLE}) {
        if (depend(access, event, spec::bit(raised), numbers_)) {
            until.raised.at(raised) = accesses_;
            relevant |= (possible & spec::bit(raised)) != 0;
        }
    }
    return relevant;
}

void Openings::skip(const Possible& possible) {
    if (std::exchange(may_differ_, false)) {
        known_ = possible();
    }
    acted_ = 0;
    forget_losses();
}

/// The world allows one only behind a change, and there it is always new.
void Openings::forget_losses() {
    if (!every_access_) {
        std::erase_if(known_, [](const Event& event) { return event.kind == Kind::lose; });
    }
}

void Openings::look(const Access& access, const std::optional<Event>& last,
                    const Possible& possible) {
    const std::uint32_t acted = std::exchange(acted_, 0);
    std::vector<Event> before;
    const bool may_differ = std::exchange(may_differ_, false);
    if (may_differ) {
        before = std::exchange(known_, possible());
    }
    for (const Event& event : known_) {
        const std::uint32_t touched =
            event.queue == Event::kWholeCard ? ~0U : spec::bit(event.queue);
        const bool cuts = cuts_in(event) && (acted & touched) != 0;
        const bool orders = last && depend(*last, event);
        const bool is_new = may_differ && !std::ranges::contains(before, event);
        const bool matters =
            is_new || orders || cuts || depend(access, event, raises(event), numbers_);
        // Of two events in any order, one order is enough.
        const bool again = last && !orders && !is_new && event < *last;
        if (every_access_ || (matters && !again)) {
            found_.push_back({.access = static_cast<std::uint16_t>(accesses_ - 1), .event = event});
            may_raise_.push_back(may_raise(event));
        }
    }
    forget_losses();
}

bool Openings::cuts_in(const Event& event) const {
    return event.kind == Kind::change &&
           plan_->changes.at(event.what).kind != HostChange::Kind::command;
}

bool Openings::matters_later(const Choice& choice, std::uint32_t may_raise) const {
    const std::uint8_t queue = choice.event.queue;
    const Until& until = queue == Event::kWholeCard ? until_.back() : until_.at(queue);
    std::uint16_t last = cuts_in(choice.event) ? std::max(until.any, until.acted) : until.any;
    for (const std::uint32_t raised : spec::SetBits{may_raise}) {
        last = std::max(last, until.raised.at(raised));
    }
    return choice.event.kind == Kind::lose || last > choice.access + 1;
}

bool Openings::meets_a_change(const Event& event) const {
    return std::ranges::any_of(plan_->changes, [&](const HostChange& change) {
        switch (change.kind) {
            case HostChange::Kind::command:
                return false;
            case HostChange::Kind::stop:
            case HostChange::Kind::enable:
                return change.queue == event.queue;
            default:
                return true;
        }
    });
}

std::vector<Choice> Openings::take(bool may_change) {
    std::vector<Choice> kept;
    for (const auto& [choice, may_raise] : std::views::zip(found_, may_raise_)) {
        // The next access is the first one of the next pass. No event changes what that one
        // does, so one behind the last access can as well come between the two.
        const bool is_inside = choice.access + 1 < accesses_;
        if (matters_later(choice, may_raise) ||
            (is_inside && (every_access_ || (may_change && meets_a_change(choice.event))))) {
            kept.push_back(choice);
        }
    }
    return kept;
}

// The event bits

std::uint32_t Openings::raises(const Event& event) const {
    if (event.kind == Kind::change) {
        return raised_by(plan_->changes.at(event.what));
    }
    if (event.kind != Kind::finish || event.place >= Event::kFenced) {
        return 0;
    }
    const Follower::Queue& at = follower_->queues().at(event.queue);
    const std::uint32_t slot = event.queue == control_queue() ? kControl : 0;
    // In ABORTING every end of an operation is the end of its chain (QUE-09).
    if (event.what != std::to_underlying(DmaStep::index) && at.state != spec::kAborting) {
        return slot;
    }
    const auto is_old_one = [&](const Follower::Chain& chain) { return is_old(chain); };
    const bool moves =
        is_old(at.chains.at(event.place)) && std::ranges::count_if(at.chains, is_old_one) == 1;
    const bool halts = !at.fetches() && at.chains.size() == 1;
    return slot | (moves ? kTable : 0) | (halts ? kQueue : 0);
}

std::uint32_t Openings::may_raise(const Event& event) const {
    if (event.kind == Kind::change &&
        plan_->changes.at(event.what).kind != HostChange::Kind::command) {
        return raised_by(plan_->changes[event.what]);
    }
    const Follower::Queue& at = follower_->queues().at(event.queue);
    if (event.queue == control_queue()) {
        // The slot takes the next command.
        return kControl | (at.fetches() ? 0 : kQueue);
    }
    if (!at.fetches()) {
        return kTable | kQueue;
    }
    // Chains return in their order, and only one with old settings moves TBL_OLDEST.
    const bool moves = event.kind == Kind::finish &&
                       std::ranges::any_of(at.chains | std::views::drop(event.place),
                                           [&](const auto& chain) { return is_old(chain); });
    return moves ? kTable : 0;
}

}  // namespace nic::explore
