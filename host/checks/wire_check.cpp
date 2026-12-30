#include "host/checks/wire_check.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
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

using reference::Counter;
using reference::Direction;
using reference::End;

bool is_access(const Observation& entry) {
    return entry.kind == Observed::read || entry.kind == Observed::write;
}

/// What is due at the time of an access comes before the access.
bool overdue(const Observation& entry, std::uint64_t due_ns) {
    return entry.time_ns > due_ns || (is_access(entry) && entry.time_ns == due_ns);
}

std::string_view rule_of(Counter counter) {
    if (counter == Counter::tx_fetched) {
        return "BEH-06";
    }
    return counter < Counter::tx_fetched ? "BEH-03" : "BEH-04";
}

}  // namespace

void WireCheck::pass_time(const Observation& at, const Timeline& before) {
    if (overdue(at, before.rings.now_ns())) {
        check_limiter(at, before);
        check_wire(at, before);
    }
    if (at.time_ns > before.rings.now_ns() && !(recorded_.empty() && received_.empty())) {
        check_cable(at);
    }
}

void WireCheck::observe(const Observation& entry, const Timeline& before) {
    if (!before.rings.followed()) {
        return;
    }
    pass_time(entry, before);
    if (entry.kind == Observed::frame_sent) {
        check_sent(entry, before);
    } else if (entry.kind == Observed::fetch && entry.address < before.rings.queues().size() &&
               before.rings.queues()[entry.address].direction == Direction::transmit) {
        const auto& queue = before.rings.queues()[entry.address];
        const auto found =
            look_at(*before.rings.memory(), queue.rings, queue.direction, queue.next);
        const std::uint64_t bytes = found.chain ? transmit_length(*found.chain) : 0;
        if (found.chain && end_of_transmit(*found.chain, true) != End::tx_length &&
            !queue.bucket.passes(entry.time_ns, bytes)) {
            const auto passes = queue.bucket.passes_at(entry.time_ns, bytes);
            fail(entry, "DEV-08", std::format("fetch of queue {}, {} bytes", entry.address, bytes),
                 passes ? std::format("at {} ns", *passes) : std::string{"never"},
                 std::format("at {} ns", entry.time_ns));
        }
        sampled();
    }
}

void WireCheck::check_limiter(const Observation& entry, const Timeline& before) {
    for (const std::uint32_t queue : spec::SetBits{before.rings.busy()}) {
        if (before.rings.queues()[queue].direction != Direction::transmit ||
            !before.rings.must_look(queue, before.device)) {
            continue;
        }
        const auto found = before.rings.look(queue);
        if (!found.chain) {
            continue;
        }
        const auto due = before.rings.passes_at(queue, *found.chain);
        // CHK-CHAIN judges a chain that has not waited.
        if (due && *due != before.rings.now_ns() && overdue(entry, *due)) {
            fail(entry, "DEV-08", std::format("fetch of queue {}", queue),
                 std::format("at {} ns", *due), "later");
        }
    }
}

void WireCheck::check_wire(const Observation& entry, const Timeline& before) {
    if (const auto sending = before.rings.sending(before.device);
        sending && overdue(entry, sending->end_ns)) {
        fail(entry, "DEV-09", std::format("frame of queue {} on the wire", sending->queue),
             std::format("left at {} ns", sending->end_ns), "later");
    }
}

void WireCheck::check_sent(const Observation& entry, const Timeline& before) {
    sampled();
    const auto sending = before.rings.sending(before.device);
    const RingView::Chain* chain = before.rings.chain(entry.address, entry.guest);
    if (chain == nullptr) {
        // FORCE does not stop a frame that is on the wire.
        chain = before.rings.discarded(entry.address, entry.guest);
    }
    if (chain != nullptr) {
        recorded_.push_back({.time_ns = entry.time_ns, .bytes = chain->bytes});
        if (chain->end == End::tx_link || chain->end == End::tx_length) {
            // CHK-COUNT has the rule.
            return;
        }
    }
    if (chain == nullptr || !sending || sending->queue != entry.address ||
        sending->chain != entry.guest || sending->end_ns != entry.time_ns ||
        entry.value != chain->frame_bytes()) {
        fail(entry, "DEV-09", "frame that leaves the wire",
             sending ? std::format("chain {} of queue {} at {} ns", sending->chain, sending->queue,
                                   sending->end_ns)
                     : std::string{"none"},
             std::format("chain {} of queue {} at {} ns, {} bytes", entry.guest, entry.address,
                         entry.time_ns, entry.value));
    }
}

void WireCheck::sent(std::uint64_t time_ns, std::span<const std::byte> frame) {
    Frame received{.time_ns = time_ns, .bytes = std::vector<std::uint8_t>(frame.size())};
    std::ranges::transform(frame, received.bytes.begin(),
                           [](std::byte byte) { return std::to_integer<std::uint8_t>(byte); });
    received_.push_back(std::move(received));
}

/// Everything of the last time is recorded and out of the cable. A frame of this time may
/// have come out ahead of its entry.
void WireCheck::check_cable(const Observation& entry) {
    const auto first = std::ranges::find(received_, entry.time_ns, &Frame::time_ns);
    std::vector<Frame> ahead{first, received_.end()};
    received_.erase(first, received_.end());
    const std::size_t common = std::min(recorded_.size(), received_.size());
    for (std::size_t i = 0; i < common; ++i) {
        if (recorded_[i].time_ns != received_[i].time_ns ||
            recorded_[i].bytes != received_[i].bytes) {
            fail(entry, "chains and DMA", "frame at the far end of the cable",
                 std::format("the {} bytes that were read, at {} ns", recorded_[i].bytes.size(),
                             recorded_[i].time_ns),
                 std::format("{} bytes at {} ns", received_[i].bytes.size(), received_[i].time_ns));
        }
    }
    if (recorded_.size() != received_.size()) {
        fail(entry, "DEV-09", "frames at the far end of the cable",
             std::to_string(recorded_.size()), std::to_string(received_.size()));
    }
    recorded_.clear();
    received_ = std::move(ahead);
}

// CHK-COUNT

void CountCheck::pass_time(const Observation& at, const Timeline& before) {
    if (at.time_ns > before.rings.now_ns() &&
        (before.rings.busy() != 0 || !before.rings.outcomes().empty())) {
        check_settled(at, before);
    }
}

/// Each frame of the last time has its outcome.
void CountCheck::check_settled(const Observation& at, const Timeline& before) {
    for (const std::uint32_t queue : spec::SetBits{before.rings.busy()}) {
        for (const RingView::Frame& frame : before.rings.queues()[queue].frames) {
            fail(at, "BEH-03", std::format("frame {} for queue {}", frame.number, frame.queue),
                 "a chain or a drop when its classification ends", "neither");
        }
    }
    for (const RingView::Outcome& outcome : before.rings.outcomes()) {
        fail(at, "BEH-03", std::format("outcome of frame {}", outcome.frame), hex(outcome.value),
             "none");
    }
}

void CountCheck::observe(const Observation& entry, const Timeline& before) {
    if (!before.rings.followed()) {
        return;
    }
    pass_time(entry, before);
    if (entry.kind == Observed::read) {
        if (const auto expected = before.rings.value(entry.address, entry.time_ns, before.device)) {
            sampled();
            if (*expected != entry.value) {
                report(entry, before, entry.address, *expected, entry.value);
            }
        }
    } else if (entry.kind == Observed::frame_end) {
        check_frame(entry, before);
    } else if (entry.kind == Observed::frame_sent) {
        const RingView::Chain* chain = before.rings.chain(entry.address, entry.guest);
        if (chain != nullptr && (chain->end == End::tx_link || chain->end == End::tx_length)) {
            fail(entry, "BEH-04", std::format("chain {} of queue {}", entry.guest, entry.address),
                 chain->end == End::tx_link ? "TX_LINK, because the link was down" : "TX_LENGTH",
                 "sent");
        }
    }
}

/// The one outcome of a frame that has selected a queue (BEH-03).
void CountCheck::check_frame(const Observation& entry, const Timeline& before) {
    sampled();
    std::optional<std::uint32_t> expected;
    for (const RingView::Queue& queue : before.rings.queues()) {
        const auto waiting =
            std::ranges::find(queue.frames, entry.address, &RingView::Frame::number);
        if (waiting != queue.frames.end()) {
            switch (waiting->finding) {
                case RingView::Finding::not_running:
                    expected = DROP_BASE + std::to_underlying(Counter::rx_queue);
                    break;
                case RingView::Finding::no_buffer:
                    expected = DROP_BASE + std::to_underlying(Counter::rx_no_buffer);
                    break;
                case RingView::Finding::ring_error:
                    expected = DROP_BASE + std::to_underlying(Counter::rx_ring_error);
                    break;
                case RingView::Finding::chain:
                    break;
            }
        }
        for (const RingView::Chain& chain : queue.chains) {
            // The entries of one time have no order.
            if (chain.frame && !chain.frame_ended && chain.frame->number == entry.address &&
                before.rings.discard_ns(chain) == entry.time_ns) {
                expected = DROP_BASE + std::to_underlying(Counter::rx_discard);
                continue;
            }
            if (chain.frame && !chain.frame_ended && chain.frame->number == entry.address &&
                before.rings.visible_ns(chain, DmaStep::index) == entry.time_ns) {
                expected = chain.outcome();
            }
        }
    }
    for (const RingView::Outcome& outcome : before.rings.outcomes()) {
        if (outcome.frame == entry.address) {
            expected = outcome.value;
        }
    }
    if (expected != entry.value) {
        fail(entry, "BEH-03", std::format("outcome of frame {}", entry.address),
             expected ? hex(*expected) : std::string{"none yet"}, hex(entry.value));
    }
}

void CountCheck::report(const Observation& entry, const Timeline& now, std::uint32_t address,
                        std::uint32_t expected, std::uint32_t actual) {
    if (const auto queue = spec::queue_register(address, now.device.numbers().queues())) {
        static constexpr std::array<std::pair<std::uint32_t, std::string_view>, 4> kNames = {
            {{REG_Q_INFLIGHT, "Q_INFLIGHT"},
             {REG_Q_BYTES, "Q_BYTES"},
             {REG_Q_THROTTLED, "Q_THROTTLED"},
             {REG_Q_AGE_US, "Q_AGE_US"}}};
        const auto* const found = std::ranges::find(
            kNames, queue->offset, &std::pair<std::uint32_t, std::string_view>::first);
        const std::string_view name = found == kNames.end() ? "register" : found->second;
        fail(entry, queue->offset == REG_Q_THROTTLED ? "DEV-08" : "queue registers",
             std::format("{} of queue {}", name, queue->queue), std::to_string(expected),
             std::to_string(actual));
        return;
    }
    const auto counter = static_cast<Counter>((address - spec::reg(spec::kCounters)) / 4);
    fail(entry, rule_of(counter),
         std::format("counter {}, {}", std::to_underlying(counter), name(counter)),
         std::to_string(expected), std::to_string(actual));
}

bool CountCheck::compare(const Observation& last, const Timeline& now, const Stimulus& card,
                         bool at_access) {
    // This runs behind every write, so it does nothing else as long as all values agree.
    sampled();
    bool final = true;
    Observation at = last;
    at.time_ns = card.now_ns();
    const auto check = [&](std::uint32_t offset, std::uint32_t expected) {
        if (const std::uint32_t actual = card.peek(offset); actual != expected) {
            report(at, now, spec::reg(offset), expected, actual);
        }
    };
    for (std::uint32_t counter = 0; counter < reference::kCounters; ++counter) {
        check(spec::kCounters + (4 * counter),
              now.rings.counters().value(static_cast<Counter>(counter)));
    }
    for (std::uint32_t queue = 0; queue < now.device.numbers().queues(); ++queue) {
        const std::uint32_t base = REG_QUEUE_BASE + (queue * REG_QUEUE_STRIDE);
        const auto expected = now.rings.queue_values(queue, at.time_ns, now.device);
        check(base + REG_Q_INFLIGHT, expected.in_flight);
        check(base + REG_Q_BYTES, expected.bytes);
        const bool later = !at_access && now.rings.may_still_look(queue, at.time_ns);
        final = final && !later;
        if (expected.throttled && !later) {
            check(base + REG_Q_THROTTLED, *expected.throttled);
        }
        check(base + REG_Q_AGE_US, expected.age_us);
    }
    return final;
}

}  // namespace nic::checks
