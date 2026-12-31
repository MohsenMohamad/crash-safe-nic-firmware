// When the device notifies the host of used chains: RNG-03 and COA-01 to COA-05 of
// docs/spec/host-interface.md.

#include <algorithm>
#include <cstdint>
#include <optional>

#include "adapter/split_ring.hpp"
#include "adapter/virtio.hpp"
#include "interface/observation.hpp"
#include "interface/settings.h"
#include "model/device_bits.hpp"
#include "model/hardware.hpp"
#include "model/limiter.hpp"
#include "model/settings.hpp"
#include "model/virtqueue.hpp"

namespace nic {
namespace {

constexpr std::uint64_t kNsPerUs = 1'000;

}  // namespace

/// What the active bank says now, so a new setting applies to waiting chains too (COA-03).
Hardware::Coalescing Hardware::coalescing(std::uint32_t queue) const {
    constexpr Coalescing kEveryChain{.chains = 1, .time_ns = 0};
    if (queue == control_queue()) {
        return kEveryChain;
    }
    const Bank& settings = state_.banks.at(state_.active_bank);
    const std::uint32_t own = SET_COALESCING + (queue * SET_COALESCING_STRIDE);
    const std::uint32_t max_packets = settings.word(own + SET_MAX_PACKETS);
    const std::uint32_t max_usecs = settings.word(own + SET_MAX_USECS);
    if (max_packets == 0 || max_usecs == 0) {
        return kEveryChain;  // COA-01
    }
    return {.chains = max_packets, .time_ns = max_usecs * kNsPerUs};
}

/// When the chains that wait are due for a notification, by their number or their time. NEVER
/// if there is none, or if only COA-05 can notify.
std::uint64_t Hardware::notification_due_ns(std::uint32_t queue) const {
    const VirtQueue& own = state_.queues.at(queue);
    if (own.unreported == 0 || (own.state != QueueState::run && own.state != QueueState::error)) {
        return NEVER;
    }
    const Coalescing limits = coalescing(queue);
    if (own.timer_expired || own.unreported >= limits.chains) {
        return state_.now_ns;
    }
    return own.first_unreported_ns + limits.time_ns;
}

std::uint64_t Hardware::next_notification_ns() const {
    std::uint64_t due = NEVER;
    for (std::uint32_t queue = 0; queue < fixed_.queue_count; ++queue) {
        due = std::min(due, notification_due_ns(queue));
    }
    return due;
}

/// A used index has become visible in `ring`. The time does not count here: more chains can be
/// used at the time at which the timer is due, and one notification covers all of them.
void Hardware::count_used_chain(std::uint32_t queue, const RingParts& ring) {
    VirtQueue& own = state_.queues.at(queue);
    if (own.unreported++ == 0) {
        own.first_unreported_ns = state_.now_ns;
        own.timer_expired = false;
    }
    const bool notifies = own.state == QueueState::run || own.state == QueueState::error;
    if (notifies && own.unreported >= coalescing(queue).chains) {
        report_used_chains(queue, ring);
    }
}

/// The timers, and the look at COMMIT (TBL-02).
void Hardware::report_due_chains() {
    for (std::uint32_t queue = 0; queue < fixed_.queue_count; ++queue) {
        if (notification_due_ns(queue) <= state_.now_ns) {
            report_used_chains(queue, present_ring(queue));
        }
    }
}

/// COA-05, for a queue with nothing in flight any more.
void Hardware::report_before_halt(std::uint32_t queue, const std::optional<RingParts>& ring) {
    VirtQueue& own = state_.queues.at(queue);
    if ((state_.host_state & RESET_REQ) != 0) {
        own.unreported = 0;
    } else if (own.unreported != 0) {
        report_used_chains(queue, ring);
    }
}

/// RNG-03. The chains count as reported in any case.
void Hardware::report_used_chains(std::uint32_t queue, const std::optional<RingParts>& ring) {
    state_.queues.at(queue).unreported = 0;
    if (!ring) {
        fault();  // The host has taken the memory of a ring in use.
        return;
    }
    const std::uint16_t flags = ring->available_flags();
    record(Observed::available_flags, queue, flags);
    if ((flags & virtio::kNoInterrupt) == 0) {
        record(Observed::notify, queue);
    }
}

/// The timer still takes its place in BEH-01, so a chain that is used now comes first.
void Hardware::expire_coalescing(std::uint32_t queue) {
    if (queue >= fixed_.queue_count) {
        fault();
        return;
    }
    if (notification_due_ns(queue) != NEVER) {
        state_.queues.at(queue).timer_expired = true;
    }
}

}  // namespace nic
