#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include "host/checks/ring_view.hpp"
#include "host/checks/spec.hpp"
#include "host/checks/suite.hpp"
#include "host/random/driver.hpp"
#include "host/random/generator.hpp"
#include "host/random/operation.hpp"
#include "host/random/random.hpp"
#include "host/reference/ring.hpp"
#include "host/reference/settings.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"

/// The half of the generator for a card with queues.
namespace nic::random {
namespace {

/// Room for a header and the longest frame.
constexpr std::uint32_t kWholeBuffer = reference::kHeaderBytes + reference::kLongestFrame;

bool is_leaving(const checks::DeviceView& device, std::uint32_t queue) {
    const std::uint32_t state = device.queue_state(queue);
    return state == checks::spec::kStopping || state == checks::spec::kAborting;
}

/// So long before a deadline the next pass is most likely the one that acts on it.
constexpr std::uint32_t kShortUs = 4;

/// Whether the firmware still has to do something for this queue.
bool is_changing(const checks::DeviceView& device, std::uint32_t queue) {
    const std::uint32_t state = device.queue_state(queue);
    const bool runs = state == checks::spec::kRun || state == checks::spec::kError;
    return is_leaving(device, queue) || device.host_enabled(queue) != runs;
}

/// The operations of a queue that have begun and not ended, as an action that ends one.
/// `stuck` asks for those only that do not end by themselves.
std::vector<FinishDma> under_way(const checks::RingView::Queue& queue, bool stuck) {
    std::vector<FinishDma> open;
    const auto add = [&](const checks::RingView::Chain& chain) {
        for (const DmaStep step :
             {DmaStep::data, DmaStep::status, DmaStep::element, DmaStep::index}) {
            const auto& operation = chain.operation(step);
            if (operation && !operation->end_ns &&
                (!stuck || operation->own_end_ns == DmaTiming::STUCK)) {
                open.push_back({.chain = chain.number, .step = step});
            }
        }
    };
    std::ranges::for_each(queue.chains, add);
    std::ranges::for_each(queue.discarded, add);
    return open;
}

/// A broken queue with a stuck operation.
bool rests(const checks::Suite& state, std::uint32_t queue) {
    return state.timeline().device.queue_state(queue) == checks::spec::kError &&
           !under_way(state.timeline().rings.queues()[queue], true).empty();
}

bool any_stuck(const checks::Suite& state) {
    return std::ranges::any_of(state.timeline().rings.queues(),
                               [](const auto& queue) { return !under_way(queue, true).empty(); });
}

/// Whether the host has to act before this queue runs again.
bool has_stopped(const checks::DeviceView& device, std::uint32_t queue) {
    return !device.host_enabled(queue) || device.queue_state(queue) == checks::spec::kError;
}

}  // namespace

RingPlan Generator::rings() {
    RingPlan plan{.entries = most_entries(profile_)};
    // Mostly the longest ring. A short one is soon full and often wraps.
    if (random_.percent(40)) {
        const auto sizes =
            static_cast<std::uint64_t>(std::countr_zero(plan.entries / kFewestEntries));
        plan.entries = kFewestEntries << random_.below(sizes + 1);
    }
    ring_entries_ = plan.entries;
    if (traits_.near_wrap || random_.percent(50)) {
        const std::uint32_t any = random_.word() & 0xFFFFU;
        const std::uint64_t steps = random_.between(1, 16);
        plan.base = traits_.near_wrap ? 0x1'0000U - static_cast<std::uint32_t>(steps) : any;
    }
    // Sometimes all operations take 1 us.
    const std::uint32_t latencies = random_.word();
    plan.latencies = random_.percent(80) ? latencies : 0;
    return plan;
}

std::uint32_t Generator::factor(Kind kind, bool up, bool stuck, std::uint32_t traffic) {
    if (kind == Kind::command) {
        return up ? 1 : 0;
    }
    if (kind == Kind::frame) {
        return stuck ? 2 * traffic : traffic;
    }
    // Until the operation is late, or the firmware gives up on it.
    return kind == Kind::wait && stuck ? 3 : 1;
}

/// Adds the weights of the kinds that only this card has, and the state-aware ones of
/// docs/verification/plan.md, Random host.
void Generator::weigh_queues(Weights& kinds, const checks::Suite& state) const {
    const checks::DeviceView& device = state.timeline().device;
    const std::uint32_t queues = device.numbers().queues();
    const bool up = device.driver_ok();
    const bool waiting = state.timeline().host.command().has_value();
    bool leaving = false;
    std::uint32_t stopped = 0;
    for (std::uint32_t queue = 0; queue < queues; ++queue) {
        leaving |= is_leaving(device, queue);
        stopped += has_stopped(device, queue) ? 1 : 0;
    }
    const bool stuck = any_stuck(state);
    const auto weight = [&](Family family, std::uint32_t value) {
        return traits_.has(family) ? value : 0;
    };
    const std::uint32_t traffic = leaving ? 4 : 1;
    const std::uint32_t life = waiting ? 4 : 1;
    for (auto& [kind, value] : kinds) {
        value *= factor(kind, up, stuck, traffic);
    }
    const std::uint32_t enable = (20 + 80 * std::min(stopped, 3U)) * std::max(traffic, life);
    const auto& rings = state.timeline().rings;
    const bool timed = scope_ >= Scope::coalescing &&
                       std::ranges::any_of(std::views::iota(0U, queues), [&](std::uint32_t queue) {
                           return rings.timer_due_ns(queue, device).has_value();
                       });
    const std::array<Random::Weighted<Kind>, 11> more = {{
        {.item = Kind::buffers,
         .weight = up ? weight(Family::receive_buffers, (stuck ? 320 : 160) * traffic) : 0},
        {.item = Kind::transmit, .weight = up ? weight(Family::transmit, 100 * traffic) : 0},
        {.item = Kind::damage,
         .weight =
             up ? weight(Family::ring_damage, (stuck ? 12 : 8) * traits_.illegal_percent) : 0},
        {.item = Kind::enable, .weight = weight(Family::queue_stops, enable)},
        {.item = Kind::doorbell, .weight = 5},
        {.item = Kind::quiet, .weight = weight(Family::quiet_rings, 8)},
        {.item = Kind::reset,
         .weight = device.reset_requested() ? 0 : weight(Family::resets, 3 * life)},
        // Without a driver there is little to do.
        {.item = Kind::start, .weight = up ? 0U : 300U},
        {.item = Kind::stick, .weight = stuck ? 0 : weight(Family::stuck_dma, 45)},
        {.item = Kind::finish, .weight = weight(Family::early_dma, 15)},
        {.item = Kind::expire, .weight = timed ? weight(Family::expired_timers, 40) : 0},
    }};
    std::ranges::copy(more, std::span{kinds}.last(more.size()).begin());
}

Action Generator::queue_action(Kind kind, const checks::Suite& state) {
    switch (kind) {
        case Kind::buffers:
            return receive_chains(state);
        case Kind::transmit:
            return transmit_chains();
        case Kind::damage:
            return damaged_chain(state);
        case Kind::enable:
            return enable(state);
        case Kind::doorbell:
            return RingDoorbell{.queue = any_queue()};
        case Kind::quiet: {
            const std::uint32_t queue = any_queue();
            return SetQuiet{.queue = queue, .on = random_.percent(40)};
        }
        case Kind::reset:
            return RequestReset{};
        case Kind::start: {
            BringUp start{.features = draw_features()};
            collect_commands(start.features);
            if (traits_.has(Family::queue_stops) && random_.percent(30)) {
                start.left_off = 1U << any_queue();
            }
            return start;
        }
        case Kind::stick: {
            // One of the next chains, whatever queue it belongs to.
            const std::uint64_t chain = state.timeline().rings.next_chain() + random_.below(4);
            return Stick{.chain = chain, .step = step()};
        }
        case Kind::expire:
            return expire(state);
        default:
            return finish(state);
    }
}

std::uint32_t Generator::any_queue() {
    return static_cast<std::uint32_t>(random_.below(checks::spec::numbers(profile_).queues()));
}

DmaStep Generator::step() {
    constexpr std::array kSteps = {DmaStep::data,    DmaStep::data,  DmaStep::status,
                                   DmaStep::element, DmaStep::index, DmaStep::index};
    return random_.pick(kSteps);
}

/// Divides these bytes between 1 and `most` descriptors. Some of them can be empty.
std::vector<Piece> Generator::split(std::uint32_t size, bool writable, std::size_t most) {
    std::vector<Piece> pieces;
    std::uint32_t left = size;
    while (left > kBufferBytes) {
        pieces.push_back({.size = kBufferBytes, .writable = writable});
        left -= kBufferBytes;
    }
    std::uint64_t more = random_.percent(60) ? 0 : random_.below(4);
    while (more > 0 && pieces.size() + 1 < most) {
        const auto part = static_cast<std::uint32_t>(random_.below(std::uint64_t{left} + 1));
        pieces.push_back({.size = part, .writable = writable});
        left -= part;
        --more;
    }
    pieces.push_back({.size = left, .writable = writable});
    return pieces;
}

OfferChains Generator::control_chain(const checks::Suite& state) {
    OfferChains chain;
    chain.queue = checks::spec::numbers(profile_).queues() - 1;
    chain.bytes = command(state);
    // One descriptor is left for the status byte.
    chain.pieces = split(static_cast<std::uint32_t>(chain.bytes.size()), false, ring_entries_ - 1);
    chain.pieces.push_back({.size = 1, .writable = true});
    return chain;
}

OfferChains Generator::receive_chains(const checks::Suite& state) {
    // Mostly for the pairs in use, because frames select no other one.
    const std::uint32_t used = state.timeline().host.model().settings().pairs;
    const std::uint64_t pairs = random_.percent(80) ? used : checks::spec::numbers(profile_).pairs;
    OfferChains chains;
    chains.queue = static_cast<std::uint32_t>(2 * random_.below(pairs));
    // Behind a stuck operation the frames of a queue pile up, until it gives them up.
    const auto& queues = state.timeline().rings.queues();
    for (std::uint32_t queue = 0; queue + 1 < queues.size(); queue += 2) {
        if (!under_way(queues[queue], true).empty() && random_.percent(80)) {
            chains.queue = queue;
        }
    }
    chains.copies = static_cast<std::uint32_t>(random_.between(1, 4));
    // Some are too small for a frame.
    const bool small = random_.percent(15);
    const auto size = static_cast<std::uint32_t>(small ? random_.between(1, 100)
                                                       : random_.between(kWholeBuffer, 3'000));
    chains.pieces = split(size, true, ring_entries_ / 2);
    chains.kick = random_.percent(50);
    return chains;
}

OfferChains Generator::transmit_chains() {
    const std::uint64_t pair = random_.below(checks::spec::numbers(profile_).pairs);
    OfferChains chains;
    chains.queue = static_cast<std::uint32_t>((2 * pair) + 1);
    chains.copies = static_cast<std::uint32_t>(random_.between(1, 3));
    // Short ones mostly, because the limiter lets few long ones pass. Some have no legal
    // length at all.
    constexpr std::array<std::uint32_t, 7> kLengths = {0,
                                                       reference::kShortestFrame - 1,
                                                       reference::kShortestFrame,
                                                       reference::kLongestFrame,
                                                       reference::kLongestFrame,
                                                       reference::kLongestFrame + 1,
                                                       kBufferBytes};
    const std::uint32_t at_limit = random_.pick(kLengths);
    const auto length = static_cast<std::uint32_t>(random_.between(60, 200));
    const std::uint32_t frame = random_.percent(20) ? at_limit : length;
    chains.pieces = split(reference::kHeaderBytes + frame, false, ring_entries_ / 2);
    // The device may also see a chain without a doorbell (DEV-11).
    chains.kick = random_.percent(85);
    return chains;
}

/// One legal chain, and what is wrong with it.
OfferChains Generator::damaged_chain(const checks::Suite& state) {
    // Most of them where frames arrive: a finding there costs a frame, and docs/verification/
    // plan.md asks for as many of those as for frames that a filter drops.
    const std::uint32_t any = any_queue();
    std::uint32_t queue = random_.percent(60) ? any & ~1U : any;
    // Or where something else is in flight, above all if it is stuck.
    std::vector<std::uint32_t> busy;
    std::vector<std::uint32_t> stuck;
    const auto& all = state.timeline().rings.queues();
    for (std::uint32_t other = 0; other < all.size(); ++other) {
        if (!under_way(all[other], false).empty()) {
            busy.push_back(other);
        }
        if (!under_way(all[other], true).empty()) {
            stuck.push_back(other);
        }
    }
    const std::uint64_t which = random_.below(10);
    if (!stuck.empty() && which < 6) {
        queue = stuck.front();
    } else if (!busy.empty() && which < 8) {
        queue = random_.pick(std::span<const std::uint32_t>{busy});
    }
    OfferChains chain;
    if (queue + 1 == checks::spec::numbers(profile_).queues()) {
        chain = control_chain(state);
    } else if (queue % 2 == 0) {
        chain = receive_chains(state);
        // Where no other chain is left, the next frame finds it.
        const std::uint32_t used = 2 * state.timeline().host.model().settings().pairs;
        for (std::uint32_t other = 0; which >= 8 && other < used; other += 2) {
            if (!state.timeline().rings.look(other).chain) {
                queue = other;
            }
        }
        chain.queue = queue;
    } else {
        chain = transmit_chains();
        chain.queue = queue;
    }
    chain.cause = static_cast<std::uint32_t>(random_.between(1, kLastCause));
    chain.variant = random_.word();
    chain.kick = true;
    if (!stuck.empty() && queue == stuck.front()) {
        // The places behind it soon run out, and then the queue looks at nothing.
        chain.copies = 1;
    }
    return chain;
}

SetEnable Generator::enable(const checks::Suite& state) {
    const checks::DeviceView& device = state.timeline().device;
    // Mostly the queues that wait for it: those that are off, broken or on their way. A
    // broken one with a stuck operation rests for a while, so that somebody sees it there.
    const bool soon = random_.percent(10);
    std::vector<std::uint32_t> queues;
    for (std::uint32_t queue = 0; queue < device.numbers().queues(); ++queue) {
        if ((has_stopped(device, queue) || is_changing(device, queue)) &&
            (soon || !rests(state, queue))) {
            queues.push_back(queue);
        }
    }
    const std::uint32_t any = any_queue();
    const std::uint32_t queue = queues.empty() || random_.percent(20)
                                    ? any
                                    : random_.pick(std::span<const std::uint32_t>{queues});
    return {.queue = queue, .on = !device.host_enabled(queue), .repair = random_.percent(70)};
}

/// Waits until something becomes late: a stuck operation of a broken queue, or a queue that
/// is about to be given up. Chance alone rarely comes near such a time.
std::optional<Operation> Generator::to_deadline(const checks::Suite& state) {
    const auto queues = std::views::iota(0U, state.timeline().device.numbers().queues());
    const bool resting =
        std::ranges::any_of(queues, [&](std::uint32_t queue) { return rests(state, queue); });
    if (resting && random_.percent(25)) {
        return Operation{.id = 0, .action = Wait{}, .place = {}, .run_ns = 21 * kMs};
    }
    const auto deadline = state.timeline().reconciler.earliest_deadline();
    if (!deadline) {
        return std::nullopt;
    }
    const std::uint32_t now_us = begin_us_ + static_cast<std::uint32_t>(now_ns_ / kUs);
    const std::uint32_t left_us = *deadline - now_us;
    if (left_us <= kShortUs || left_us > checks::spec::kDeadlineUs || !random_.percent(10)) {
        return std::nullopt;
    }
    const std::uint64_t early_ns = random_.below(kShortUs * kUs);
    return Operation{.id = 0,
                     .action = Wait{},
                     .place = {},
                     .run_ns = (left_us * kUs) - (now_ns_ % kUs) - early_ns};
}

/// A change that can meet a queue command: it comes between the read of a state and the
/// command that follows from it. Nothing if no command is due.
std::optional<Operation> Generator::race(const checks::Suite& state) {
    const checks::DeviceView& device = state.timeline().device;
    bool due = device.reset_requested();
    // One that cannot end by itself: the firmware gives up on it at a deadline.
    std::optional<std::uint32_t> late;
    bool aborting = false;
    for (std::uint32_t queue = 0; queue < device.numbers().queues(); ++queue) {
        due |= is_changing(device, queue);
        if (is_leaving(device, queue) &&
            !under_way(state.timeline().rings.queues()[queue], false).empty()) {
            late = queue;
            aborting |= device.queue_state(queue) == checks::spec::kAborting;
        }
    }
    const auto deadline = state.timeline().reconciler.earliest_deadline();
    const std::uint32_t now_us = begin_us_ + static_cast<std::uint32_t>(now_ns_ / kUs);
    const bool soon = deadline && *deadline - now_us <= kShortUs;
    const std::uint32_t usual = late || device.reset_requested() ? 30 : 12;
    if (!due || !random_.percent(soon ? 80 : usual)) {
        return std::nullopt;
    }
    // There is only one until the driver starts again, and it ends STOPPING at once. So more
    // of them come later.
    const std::uint32_t resets = aborting ? 10 : 2;
    const std::array<Random::Weighted<Kind>, 3> kinds = {{
        {.item = Kind::enable, .weight = traits_.has(Family::queue_stops) ? 4U : 0U},
        {.item = Kind::finish, .weight = traits_.has(Family::early_dma) ? 3U : 0U},
        {.item = Kind::reset, .weight = traits_.has(Family::resets) ? resets : 0U},
    }};
    if (std::ranges::all_of(kinds, [](const auto& kind) { return kind.weight == 0; })) {
        return std::nullopt;
    }
    const Kind kind = random_.weighted(std::span<const Random::Weighted<Kind>>{kinds});
    Operation operation;
    operation.action = queue_action(kind, state);
    if (late && random_.percent(75)) {
        if (kind == Kind::enable) {
            operation.action = SetEnable{.queue = *late, .on = !device.host_enabled(*late)};
        } else if (kind == Kind::finish) {
            const auto open = under_way(state.timeline().rings.queues()[*late], false);
            operation.action = random_.pick(std::span<const FinishDma>{open});
        }
    }
    // Mostly near the beginning of a pass: of the next one, or of the one at the deadline.
    constexpr std::array<std::uint64_t, 4> kLast = {12, 12, 30, 80};
    const std::uint64_t any = random_.pick(kLast);
    const std::uint64_t last = soon ? kLast[0] : any;
    const bool waits = random_.percent(late ? 80 : 30);
    const auto access = static_cast<std::uint32_t>(random_.between(1, last));
    operation.place = Place{.access = access, .after = random_.percent(50)};
    operation.run_ns = random_.below(waits ? 12 * kMs : 50 * kUs);
    return operation;
}

/// Mostly a timer that runs.
ExpireCoalescing Generator::expire(const checks::Suite& state) {
    const checks::DeviceView& device = state.timeline().device;
    std::vector<std::uint32_t> running;
    for (std::uint32_t queue = 0; queue < device.numbers().queues(); ++queue) {
        if (state.timeline().rings.timer_due_ns(queue, device)) {
            running.push_back(queue);
        }
    }
    const std::uint32_t any = any_queue();
    return {.queue = running.empty() || random_.percent(5)
                         ? any
                         : random_.pick(std::span<const std::uint32_t>{running})};
}

/// Lets the time of a notification and the last chain that it needs meet at one moment. While
/// the queue runs, the time comes to the chain. In STOPPING no timer can be ended, so there
/// the chain comes to the time.
std::optional<Operation> Generator::meet_timer(const checks::Suite& state) {
    if (scope_ < Scope::coalescing || !traits_.has(Family::expired_timers)) {
        return std::nullopt;
    }
    const checks::DeviceView& device = state.timeline().device;
    const checks::RingView& rings = state.timeline().rings;
    for (std::uint32_t queue = 0; queue < device.numbers().queues(); ++queue) {
        const checks::RingView::Queue& at = rings.queues()[queue];
        const reference::Coalescing setting = rings.coalescing(queue, device);
        const auto due_ns = at.unreported.due_ns(setting);
        if (!due_ns || at.chains.empty() || at.unreported.number() + 1 < setting.packets) {
            continue;
        }
        // A stop that finds both a timer and a stuck operation lasts until the time is over.
        const std::uint32_t life = device.queue_state(queue);
        if (life == checks::spec::kRun && device.host_enabled(queue) &&
            traits_.has(Family::queue_stops) && !under_way(at, true).empty() &&
            random_.percent(30)) {
            return Operation{.id = 0,
                             .action = SetEnable{.queue = queue, .on = false},
                             .place = {},
                             .run_ns = random_.below(50 * kUs)};
        }
        const auto used_ns = rings.visible_ns(at.chains.front(), DmaStep::index);
        if (auto next = life == checks::spec::kStopping
                            ? bring_chain(at.chains.front(), used_ns, *due_ns)
                            : bring_timer(queue, used_ns)) {
            return next;
        }
    }
    return std::nullopt;
}

/// The chain is used at the time at which the notification is due.
std::optional<Operation> Generator::bring_chain(const checks::RingView::Chain& chain,
                                                std::optional<std::uint64_t> used_ns,
                                                std::uint64_t due_ns) const {
    const auto& index = chain.operation(DmaStep::index);
    if (!index || (used_ns && *used_ns <= due_ns)) {
        return std::nullopt;
    }
    const bool element = chain.is_over(DmaStep::element);
    const auto finish = [&](DmaStep step) {
        return Operation{.id = 0,
                         .action = FinishDma{.chain = chain.number, .step = step},
                         .place = {},
                         .run_ns = 0};
    };
    if (!element && index->own_end_ns > now_ns_) {
        // From then on it waits for the element (DEV-10).
        return finish(DmaStep::index);
    }
    return due_ns == now_ns_ ? finish(element ? DmaStep::index : DmaStep::element)
                             : wait_until(due_ns);
}

/// The timer is ended at the time at which the chain is used.
std::optional<Operation> Generator::bring_timer(std::uint32_t queue,
                                                std::optional<std::uint64_t> used_ns) {
    if (!used_ns) {
        return std::nullopt;
    }
    if (*used_ns == now_ns_) {
        return Operation{
            .id = 0, .action = ExpireCoalescing{.queue = queue}, .place = {}, .run_ns = 0};
    }
    const auto wait = wait_until(*used_ns);
    return wait && random_.percent(25) ? wait : std::nullopt;
}

/// Nothing if the time is over or too far away.
std::optional<Operation> Generator::wait_until(std::uint64_t time_ns) const {
    if (time_ns <= now_ns_ || time_ns - now_ns_ >= 50 * kMs) {
        return std::nullopt;
    }
    return Operation{.id = 0, .action = Wait{}, .place = {}, .run_ns = time_ns - now_ns_};
}

/// Ends an operation before its time, mostly the stuck one if there is one.
Action Generator::finish(const checks::Suite& state) {
    std::vector<FinishDma> open;
    std::vector<FinishDma> stuck;
    for (const checks::RingView::Queue& queue : state.timeline().rings.queues()) {
        open.append_range(under_way(queue, false));
        stuck.append_range(under_way(queue, true));
    }
    if (open.empty()) {
        return Wait{};
    }
    const bool late = !stuck.empty() && random_.percent(60);
    return random_.pick(std::span<const FinishDma>{late ? stuck : open});
}

}  // namespace nic::random
