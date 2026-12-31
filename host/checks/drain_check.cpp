#include "host/checks/drain_check.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <numeric>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "host/checks/check.hpp"
#include "host/checks/device_view.hpp"
#include "host/checks/pass_view.hpp"
#include "host/checks/ring_view.hpp"
#include "host/checks/spec.hpp"
#include "host/reference/ring.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"

namespace nic::checks {
namespace {

constexpr std::uint32_t number(reference::Counter counter) { return std::to_underlying(counter); }

/// Every outcome of a received frame, and every outcome of a fetched TX chain.
constexpr std::array kReceived = {
    number(reference::Counter::rx_delivered), number(reference::Counter::rx_length),
    number(reference::Counter::rx_link),      number(reference::Counter::rx_mode),
    number(reference::Counter::rx_vlan),      number(reference::Counter::rx_queue),
    number(reference::Counter::rx_no_buffer), number(reference::Counter::rx_buffer_size),
    number(reference::Counter::rx_discard),   number(reference::Counter::rx_ring_error)};
constexpr std::array kFetched = {
    number(reference::Counter::tx_sent), number(reference::Counter::tx_length),
    number(reference::Counter::tx_link), number(reference::Counter::tx_discard)};

std::uint32_t counter(const Stimulus& card, std::uint32_t of) {
    return card.peek(spec::kCounters + (4 * of));
}

}  // namespace

std::string open_work(const Timeline& timeline) {
    std::string open;
    const auto add = [&](bool left, const std::string& what) {
        if (left) {
            open += (open.empty() ? "" : ", ") + what;
        }
    };
    add(!timeline.host.frames().empty(), "a frame in classification");
    add(timeline.host.command().has_value(), "a command in the slot");
    std::size_t chains = 0;
    std::uint32_t unreported = 0;
    bool leaves = false;
    for (std::uint32_t queue = 0; queue < timeline.rings.queues().size(); ++queue) {
        const RingView::Queue& at = timeline.rings.queues()[queue];
        const std::uint32_t state = timeline.device.queue_state(queue);
        chains += at.chains.size();
        unreported += at.unreported.number();
        leaves |= state == spec::kStopping || state == spec::kAborting;
    }
    add(chains != 0, std::format("{} chains", chains));
    if (timeline.part >= 2) {
        add(unreported != 0, "a notification");
        add(leaves, "a queue that stops");
        add(timeline.rings.sending(timeline.device).has_value(), "a frame on the wire");
        add(timeline.device.reset_requested(), "a reset");
    }
    add(!timeline.device.table_is_idle(), "an old generation");
    add(timeline.device.events() != 0, "events " + event_names(timeline.device.events()));
    return open;
}

void DrainCheck::shut_down(const Observation& last, const Timeline& now, const Stimulus& card) {
    if (now.part < 2) {
        return;
    }
    sampled();
    const std::string open = open_work(now);
    require_none(last, !open.empty(), "work at the shutdown", open);
    check_queues(last, now, card);
    const std::uint32_t oldest = card.peek(REG_TBL_OLDEST);
    const std::uint32_t generation = card.peek(REG_TBL_GEN);
    if (oldest != generation) {
        fail(last, "SYS-06", "TBL_OLDEST at the shutdown", std::to_string(generation),
             std::to_string(oldest));
    }
    check_equation(last, card, "BEH-03", number(reference::Counter::rx_received), kReceived);
    check_equation(last, card, "BEH-04", number(reference::Counter::tx_fetched), kFetched);
}

void DrainCheck::check_queues(const Observation& last, const Timeline& now, const Stimulus& card) {
    for (std::uint32_t queue = 0; queue < now.device.numbers().queues(); ++queue) {
        const std::uint32_t in_flight =
            card.peek(REG_QUEUE_BASE + (queue * REG_QUEUE_STRIDE) + REG_Q_INFLIGHT);
        require_none(last, in_flight != 0, std::format("Q_INFLIGHT of queue {}", queue),
                     std::to_string(in_flight));
    }
}

void DrainCheck::require_none(const Observation& last, bool left, std::string_view what,
                              std::string actual) {
    if (left) {
        fail(last, "SYS-06", what, "none", std::move(actual));
    }
}

/// Modulo 2^32, like the counters.
void DrainCheck::check_equation(const Observation& last, const Stimulus& card,
                                std::string_view rule, std::uint32_t all,
                                std::span<const std::uint32_t> outcomes) {
    const std::uint32_t sum = std::accumulate(
        outcomes.begin(), outcomes.end(), std::uint32_t{0},
        [&](std::uint32_t total, std::uint32_t of) { return total + counter(card, of); });
    if (const std::uint32_t begun = counter(card, all); begun != sum) {
        fail(last, rule, "sum of the outcomes", std::to_string(begun), std::to_string(sum));
    }
}

}  // namespace nic::checks
