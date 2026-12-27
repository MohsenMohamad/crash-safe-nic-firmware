#include "host/checks/ring_check.hpp"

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
#include "interface/settings.h"
#include "interface/testbench.hpp"

namespace nic::checks {
namespace {

using reference::Cause;
using reference::Direction;

constexpr std::array<std::string_view, 4> kSteps = {"data", "status", "element", "index"};

std::string_view name(DmaStep step) { return kSteps.at(std::to_underlying(step)); }

std::string chain_name(std::uint32_t queue, std::uint64_t chain) {
    return std::format("chain {} of queue {}", chain, queue);
}

/// Everything of the last time has happened: this entry belongs to a later one.
bool is_later(const Observation& entry, const Timeline& before) {
    return entry.time_ns > before.rings.now_ns();
}

/// The first byte at which guest memory differs.
struct Mismatch {
    std::uint64_t address = 0;
    std::uint8_t expected = 0;
    std::uint8_t actual = 0;
};
std::optional<Mismatch> compare(const reference::Memory& memory, std::uint64_t address,
                                std::span<const std::uint8_t> expected) {
    const auto actual = memory.find(address, expected.size());
    if (!actual) {
        return std::nullopt;
    }
    const auto differs = std::ranges::mismatch(*actual, std::as_bytes(expected));
    if (differs.in1 == actual->end()) {
        return std::nullopt;
    }
    const auto offset = static_cast<std::size_t>(differs.in1 - actual->begin());
    return Mismatch{.address = address + offset,
                    .expected = expected[offset],
                    .actual = std::to_integer<std::uint8_t>(*differs.in1)};
}

/// The error that a frame has met in this RX queue at this time.
Cause error_of_frame(const RingView::Queue& queue, std::uint64_t time_ns) {
    return queue.found_error && queue.found_error->first == time_ns ? queue.found_error->second
                                                                    : Cause::none;
}

std::string cause_text(Cause cause) {
    return cause == Cause::none
               ? std::string{"no error"}
               : std::format("{} by {}", std::to_underlying(cause), rule_of(cause));
}

}  // namespace

// CHK-RING

void RingCheck::pass_time(const Observation& at, const Timeline& before) {
    if (is_later(at, before)) {
        check_settled(at, before);
    }
}

void RingCheck::observe(const Observation& entry, const Timeline& before) {
    if (!before.rings.followed()) {
        return;
    }
    pass_time(entry, before);
    switch (entry.kind) {
        case Observed::level:
            check_level(entry, before);
            break;
        case Observed::available_index:
            check_available(entry, before);
            break;
        case Observed::fetch:
            check_fetch(entry, before);
            break;
        case Observed::used_element:
            check_element(entry, before);
            break;
        case Observed::used_index:
            check_index(entry, before);
            break;
        case Observed::notify:
            if (entry.address < before.rings.queues().size()) {
                const auto& report = before.rings.queues()[entry.address].report;
                if (report.time_ns != entry.time_ns || report.flag_reads <= report.notified) {
                    fail(entry, "VHU-07", std::format("notify of queue {}", entry.address),
                         "after a read of avail.flags behind the used index", "without one");
                }
            }
            break;
        default:
            break;
    }
}

/// A bad ring has stopped its queue at the moment of the look.
void RingCheck::check_settled(const Observation& entry, const Timeline& before) {
    for (const std::uint32_t queue : spec::SetBits{before.rings.busy()}) {
        const auto& at = before.rings.queues()[queue];
        const std::uint64_t now_ns = before.rings.now_ns();
        Cause cause = Cause::none;
        if (at.direction == Direction::receive) {
            cause = error_of_frame(at, now_ns);
            if (at.told_error && at.told_error->first == now_ns) {
                check_error(entry, queue, cause, at.told_error->second);
                cause = Cause::none;
            }
        } else if (before.rings.must_look(queue, before.device)) {
            cause = before.rings.look(queue).cause;
        }
        if (cause != Cause::none && RingView::fetches(queue, before.device)) {
            fail(entry, rule_of(cause), std::format("state of queue {}", queue),
                 std::format("ERROR with cause {}", cause_text(cause)), "RUN");
        }
        if (before.device.queue_state(queue) == spec::kError && at.told_error &&
            at.told_error->second == 0) {
            fail(entry, "queue states", std::format("Q_ERR of queue {} in ERROR", queue), "a cause",
                 "0");
        }
    }
}

void RingCheck::check_level(const Observation& entry, const Timeline& before) {
    const auto found = spec::queue_register(entry.address, before.device.numbers().queues());
    if (!found) {
        return;
    }
    if (found->offset == REG_Q_STATE && entry.value != spec::kError) {
        fail(entry, "queue states", std::format("Q_STATE of queue {}", found->queue),
             "5, the only state that a queue enters by itself here", std::to_string(entry.value));
    }
    if (found->offset != REG_Q_ERR) {
        return;
    }
    sampled();
    const RingView::Queue& queue = before.rings.queues().at(found->queue);
    if (queue.direction != Direction::receive) {
        // The state may have changed ahead of the cause, and ahead of the used index that
        // makes a place, at the same time.
        const bool looks =
            queue.chains.size() < before.rings.places(found->queue) ||
            before.rings.visible_ns(queue.chains.front(), DmaStep::index) == entry.time_ns;
        check_error(entry, found->queue,
                    looks ? before.rings.look(found->queue).cause : Cause::none, entry.value);
        return;
    }
    // The end of the classification may follow at the same time.
    const Cause expected = error_of_frame(queue, entry.time_ns);
    const bool may_follow = std::ranges::any_of(before.host.frames(), [&](const auto& frame) {
        return frame.second.end_ns == entry.time_ns;
    });
    if (expected != Cause::none || !may_follow) {
        check_error(entry, found->queue, expected, entry.value);
    }
}

void RingCheck::check_error(const Observation& entry, std::uint32_t queue, Cause expected,
                            std::uint32_t told) {
    if (told != std::to_underlying(expected)) {
        const bool known = told <= std::to_underlying(Cause::size);
        const Cause named = known ? static_cast<Cause>(told) : Cause::none;
        fail(entry, rule_of(expected == Cause::none ? named : expected),
             std::format("Q_ERR of queue {}", queue), cause_text(expected), std::to_string(told));
    }
}

void RingCheck::check_available(const Observation& entry, const Timeline& before) {
    if (entry.address >= before.rings.queues().size()) {
        return;
    }
    const auto& queue = before.rings.queues()[entry.address];
    const std::uint16_t shown = before.rings.memory()->load16(queue.rings.available + 2);
    if (before.device.queue_state(entry.address) == spec::kDisabled) {
        fail(entry, "SYS-05", std::format("read of the ring of queue {}", entry.address), "none",
             "read in DISABLED");
    } else if (entry.value != shown) {
        fail(entry, "VHU-07", std::format("available index of queue {}", entry.address),
             std::to_string(shown), std::to_string(entry.value));
    }
}

void RingCheck::check_fetch(const Observation& entry, const Timeline& before) {
    if (entry.address >= before.rings.queues().size()) {
        return;
    }
    sampled();
    const auto& queue = before.rings.queues()[entry.address];
    const auto found = look_at(*before.rings.memory(), queue.rings, queue.direction, queue.next);
    if (found.cause != Cause::none) {
        fail(entry, rule_of(found.cause), std::format("ring of queue {}", entry.address),
             std::format("no fetch, cause {}", cause_text(found.cause)),
             std::format("fetch of head {}", entry.value));
        return;
    }
    if (!found.chain || found.chain->head != entry.value) {
        fail(entry, "RNG-01",
             std::format("fetch of queue {} at index {}", entry.address, queue.next),
             found.chain ? std::format("head {}", found.chain->head)
                         : std::string{"none, the ring is empty"},
             std::format("head {}", entry.value));
        return;
    }
    // Both differences wrap, as RNG-01 says.
    if (!queue.seen || *queue.seen == queue.next) {
        fail(entry, "VHU-07", std::format("fetch of queue {}", entry.address),
             "an available index that was read and covers it",
             queue.seen ? std::format("{} was read last", *queue.seen)
                        : std::string{"not read since START"});
    }
}

void RingCheck::check_element(const Observation& entry, const Timeline& before) {
    if (entry.address >= before.rings.queues().size()) {
        return;
    }
    sampled();
    const auto& queue = before.rings.queues()[entry.address];
    // The chains whose element is visible already wait for their index.
    const auto next = std::ranges::find_if(
        queue.chains, [](const RingView::Chain& chain) { return !chain.returned; });
    if (next == queue.chains.end() || next->number != entry.guest) {
        fail(entry, "DEV-07", std::format("used element of queue {}", entry.address),
             next == queue.chains.end() ? std::string{"none"}
                                        : std::format("chain {}, the oldest", next->number),
             std::format("chain {}", entry.guest));
        return;
    }
    const std::uint16_t slot = queue.rings.slot(next->used);
    if (entry.value != slot) {
        fail(entry, "RNG-01", std::format("slot of {}", chain_name(entry.address, entry.guest)),
             std::to_string(slot), std::to_string(entry.value));
        return;
    }
    const std::uint64_t address = queue.rings.used_element(next->used);
    const std::uint32_t head = next->memory->load32(address);
    const std::uint32_t length = next->memory->load32(address + 4);
    if (head != next->content.head) {
        fail(entry, "DEV-07", std::format("head in {}", chain_name(entry.address, entry.guest)),
             std::to_string(next->content.head), std::to_string(head));
    } else if (length != next->used_length()) {
        fail(entry, "RNG-04",
             std::format("used length of {}", chain_name(entry.address, entry.guest)),
             std::to_string(next->used_length()), std::to_string(length));
    }
}

void RingCheck::check_index(const Observation& entry, const Timeline& before) {
    if (entry.address >= before.rings.queues().size()) {
        return;
    }
    const auto& queue = before.rings.queues()[entry.address];
    if (queue.chains.empty() || queue.chains.front().number != entry.guest) {
        fail(entry, "DEV-07", std::format("used index of queue {}", entry.address),
             queue.chains.empty() ? std::string{"none, no chain is in flight"}
                                  : std::format("for chain {}", queue.chains.front().number),
             std::format("for chain {}", entry.guest));
        return;
    }
    const RingView::Chain& chain = queue.chains.front();
    if (!chain.returned) {
        fail(entry, "RNG-02",
             std::format("used index for {}", chain_name(entry.address, entry.guest)),
             "behind its used element", "ahead of it");
        return;
    }
    const auto index = static_cast<std::uint16_t>(chain.used + 1);
    const std::uint16_t shown = chain.memory->load16(queue.rings.used + 2);
    if (entry.value != index || shown != index) {
        fail(entry, "RNG-01", std::format("used index of queue {}", entry.address),
             std::to_string(index),
             std::format("{} in the entry, {} in the ring", entry.value, shown));
    }
}

void RingCheck::check_base(const Observation& last, const Timeline& now, const Stimulus& card) {
    for (std::uint32_t queue = 0; queue < now.rings.queues().size(); ++queue) {
        const auto& at = now.rings.queues()[queue];
        const std::uint32_t state = now.device.queue_state(queue);
        if (!at.setup || state == spec::kRun) {
            continue;
        }
        const std::uint16_t expected = state == spec::kDisabled ? at.setup->base : at.next;
        if (const std::uint16_t answer = card.next_fetch(queue); answer != expected) {
            fail(last, "VHU-04", std::format("next index of queue {}", queue),
                 std::to_string(expected), std::to_string(answer));
        }
    }
}

// CHK-CHAIN

namespace {

/// The operation that a chain should have begun by now, or nothing. `first`: every chain
/// before it has begun its index.
std::string_view due_step(const RingView::Chain& chain, Direction direction, bool first,
                          bool command_waits) {
    if (chain.has_data() && !chain.operation(DmaStep::data)) {
        return "data";
    }
    if (direction == Direction::control && !chain.worked && chain.is_over(DmaStep::data) &&
        !command_waits && !chain.operation(DmaStep::status)) {
        return "status";
    }
    if (first && chain.worked && !chain.operation(DmaStep::index)) {
        return "element and index";
    }
    return {};
}

}  // namespace

void ChainCheck::pass_time(const Observation& at, const Timeline& before) {
    if (is_later(at, before)) {
        check_settled(at, before);
    }
}

void ChainCheck::observe(const Observation& entry, const Timeline& before) {
    if (!before.rings.followed()) {
        return;
    }
    pass_time(entry, before);
    if (entry.kind == Observed::fetch) {
        check_fetch(entry, before);
    } else if (entry.kind == Observed::dma_begin) {
        check_begin(entry, before);
    } else if (entry.kind == Observed::discard) {
        fail(entry, "SYS-06", chain_name(entry.address, entry.guest),
             "returned, because no queue was aborted", "discarded");
    }
}

/// What the last time has left undone.
void ChainCheck::check_settled(const Observation& entry, const Timeline& before) {
    for (const std::uint32_t queue : spec::SetBits{before.rings.busy()}) {
        const auto& at = before.rings.queues()[queue];
        check_ring_is_followed(entry, before, queue);
        bool first = true;
        for (const RingView::Chain& chain : at.chains) {
            const std::string_view due =
                due_step(chain, at.direction, first, before.host.command().has_value());
            if (!due.empty()) {
                fail(entry, "DEV-10", chain_name(queue, chain.number),
                     std::format("{} begins at {} ns", due, before.rings.now_ns()), "not begun");
            }
            first = first && chain.operation(DmaStep::index).has_value();
        }
    }
}

void ChainCheck::check_ring_is_followed(const Observation& entry, const Timeline& before,
                                        std::uint32_t queue) {
    if (!before.rings.must_look(queue, before.device)) {
        return;
    }
    const auto found = before.rings.look(queue);
    if (found.chain && before.rings.passes_at(queue, *found.chain) == before.rings.now_ns()) {
        fail(entry, "DEV-11",
             std::format("ring of queue {} at index {}", queue, before.rings.queues()[queue].next),
             std::format("fetch of head {} at {} ns", found.chain->head, before.rings.now_ns()),
             "not fetched");
    }
}

void ChainCheck::check_fetch(const Observation& entry, const Timeline& before) {
    if (entry.address >= before.rings.queues().size()) {
        fail(entry, "record", "queue of a fetch", "one that exists", std::to_string(entry.address));
        return;
    }
    sampled();
    const auto& queue = before.rings.queues()[entry.address];
    if (entry.guest != before.rings.next_chain()) {
        fail(entry, "record", "number of the chain", std::to_string(before.rings.next_chain()),
             std::to_string(entry.guest));
    }
    if (!RingView::fetches(entry.address, before.device)) {
        fail(entry, before.device.reset_requested() ? "QUE-06" : "queue states",
             std::format("fetch of queue {}", entry.address), "in RUN, and no reset is requested",
             std::format("in state {}", before.device.queue_state(entry.address)));
        return;
    }
    if (queue.direction == Direction::receive) {
        if (!std::ranges::contains(queue.frames, RingView::Finding::chain,
                                   &RingView::Frame::finding)) {
            fail(entry, "DEV-07", std::format("fetch of queue {}", entry.address),
                 "for a frame that has selected it", "without one");
        }
    } else if (queue.chains.size() >= before.rings.places(entry.address)) {
        fail(entry, "DEV-07", std::format("chains of queue {} in flight", entry.address),
             std::format("{} at most", before.rings.places(entry.address)),
             std::to_string(queue.chains.size() + 1));
    }
}

void ChainCheck::check_begin(const Observation& entry, const Timeline& before) {
    const RingView::Chain* chain = before.rings.chain(entry.address, entry.guest);
    if (chain == nullptr || entry.value > std::to_underlying(DmaStep::index)) {
        fail(entry, "chains and DMA", "start of an operation", "for a chain in flight",
             std::format("step {} of {}", entry.value, chain_name(entry.address, entry.guest)));
        return;
    }
    const auto step = static_cast<DmaStep>(entry.value);
    const auto& queue = before.rings.queues()[entry.address];
    const bool control = queue.direction == Direction::control;
    bool legal = false;
    std::string_view when;
    switch (step) {
        case DmaStep::data:
            legal = chain->has_data();
            when = "for a chain that moves bytes";
            break;
        case DmaStep::status:
            legal = control && chain->is_over(DmaStep::data) && !before.host.command();
            when = "at CC_DONE";
            break;
        case DmaStep::element:
        case DmaStep::index: {
            legal = chain->worked;
            for (const RingView::Chain& earlier : queue.chains) {
                if (earlier.number == chain->number) {
                    break;
                }
                // Those of one time may be recorded in any order.
                legal = legal && (earlier.operation(step) || earlier.worked);
            }
            when = "behind steps 5 and 6, and behind that of the chain before";
            break;
        }
    }
    if (!legal || chain->operation(step)) {
        fail(entry, "DEV-10",
             std::format("start of {} of {}", name(step), chain_name(entry.address, entry.guest)),
             std::format("once, {}", when), chain->operation(step) ? "a second one" : "too early");
    }
}

// CHK-DMA

namespace {

bool ends_now(const Observation& entry, const std::optional<RingView::Operation>& operation) {
    return operation && (!operation->end_ns || *operation->end_ns == entry.time_ns);
}

/// The used ring has a check of its own, which knows the order of the chains.
bool writes_used_ring(const Observation& entry, const RingView::Queue& queue,
                      const RingView::Chain& chain) {
    return (ends_now(entry, chain.operation(DmaStep::element)) && entry.value == 8 &&
            entry.guest == queue.rings.used_element(chain.used)) ||
           (ends_now(entry, chain.operation(DmaStep::index)) && entry.value == 2 &&
            entry.guest == queue.rings.used + 2);
}

}  // namespace

void DmaCheck::pass_time(const Observation& at, const Timeline& before) {
    if (is_later(at, before) || at.kind == Observed::read || at.kind == Observed::write ||
        at.kind == Observed::closed) {
        check_settled(at, before);
    }
}

void DmaCheck::observe(const Observation& entry, const Timeline& before) {
    if (!before.rings.followed()) {
        return;
    }
    pass_time(entry, before);
    if (entry.kind == Observed::guest_write) {
        check_write(entry, before);
    } else if (entry.kind == Observed::dma_end) {
        check_end(entry, before);
    } else if (entry.kind == Observed::used_index) {
        if (const auto* chain = before.rings.chain(entry.address, entry.guest); chain != nullptr) {
            check_buffers(entry, *chain);
        }
    }
}

void DmaCheck::check_settled(const Observation& entry, const Timeline& before) {
    if (before.rings.busy() == 0 && entry.kind != Observed::closed) {
        return;
    }
    for (const std::uint32_t number : spec::SetBits{before.rings.busy()}) {
        const RingView::Queue& queue = before.rings.queues()[number];
        if (is_later(entry, before) && !queue.ending.empty()) {
            fail(entry, "DEV-10", std::format("end of index of chain {}", queue.ending.front()),
                 "at the time of its used index", "none");
        }
        for (const RingView::Chain& chain : queue.chains) {
            for (const DmaStep step :
                 {DmaStep::data, DmaStep::status, DmaStep::element, DmaStep::index}) {
                check_operation(entry, before, chain, step);
            }
            if (entry.kind == Observed::closed && chain.frame && chain.is_over(DmaStep::data)) {
                check_buffers(entry, chain);
            }
        }
    }
    for (const RingView::UsedRing& ring : before.rings.used_rings()) {
        const auto& report = before.rings.queues().at(ring.queue).report;
        const bool returned = report.used != 0 && report.time_ns == before.rings.now_ns();
        // At the end each ring counts, also that of a queue without a chain.
        if ((is_later(entry, before) && returned) ||
            (entry.kind == Observed::closed && ring.memory == before.rings.memory())) {
            check_used_ring(entry, ring, before);
        }
    }
}

/// An operation ends when it is due, and then its bytes are there.
void DmaCheck::check_operation(const Observation& entry, const Timeline& before,
                               const RingView::Chain& chain, DmaStep step) {
    const auto& operation = chain.operation(step);
    if (!operation) {
        return;
    }
    // Only a failure needs the text.
    const auto which = [&] {
        return std::format("{} of {}", name(step), chain_name(chain.queue, chain.number));
    };
    if (!operation->end_ns) {
        // What is due at the time of an access comes before the access.
        const bool access = entry.kind == Observed::read || entry.kind == Observed::write;
        const auto due = before.rings.visible_ns(chain, step);
        if (due && (entry.time_ns > *due || (access && entry.time_ns == *due))) {
            fail(entry, "DEV-10", "end of " + which(), std::format("at {} ns", *due), "later");
        }
        return;
    }
    if (!is_later(entry, before)) {
        return;
    }
    if (step == DmaStep::index || (step == DmaStep::element && !chain.returned)) {
        fail(entry, "DEV-10", which(), "visible at its end", "not visible");
    }
    if (step == DmaStep::status || (step == DmaStep::data && chain.frame)) {
        std::uint64_t bytes = 0;
        for (const RingView::Piece& piece : chain.pieces) {
            bytes += piece.touched;
        }
        if (operation->written != bytes) {
            fail(entry, "DEV-12", std::format("bytes that {} has written", which()),
                 std::to_string(bytes), std::to_string(operation->written));
        }
    }
}

void DmaCheck::check_write(const Observation& entry, const Timeline& before) {
    sampled();
    if (entry.address < before.rings.queues().size() && entry.value != 0) {
        const auto& queue = before.rings.queues()[entry.address];
        for (const RingView::Chain& chain : queue.chains) {
            if (writes_used_ring(entry, queue, chain) || writes_buffers(entry, chain)) {
                return;
            }
        }
    }
    fail(entry, "DEV-12", std::format("write of {} bytes at {:#x}", entry.value, entry.guest),
         "by an operation that ends now", "by none");
}

/// Whether all bytes of a write belong to this chain. A wrong one among them fails.
bool DmaCheck::writes_buffers(const Observation& entry, const RingView::Chain& chain) {
    if (!ends_now(entry, chain.operation(DmaStep::data)) &&
        !ends_now(entry, chain.operation(DmaStep::status))) {
        return false;
    }
    std::uint64_t at = entry.guest;
    const std::uint64_t end = entry.guest + entry.value;
    while (at != end) {
        const auto piece = std::ranges::find_if(chain.pieces, [&](const RingView::Piece& each) {
            return at >= each.address && at - each.address < each.touched;
        });
        if (piece == chain.pieces.end()) {
            return false;
        }
        const std::uint64_t offset = at - piece->address;
        const std::uint64_t size = std::min(end - at, piece->touched - offset);
        if (const auto wrong =
                compare(*chain.memory, at, std::span{piece->after}.subspan(offset, size))) {
            fail(entry, chain.frame ? "RNG-05" : "CTL-01",
                 std::format("byte at {:#x} of {}", wrong->address,
                             chain_name(entry.address, chain.number)),
                 std::format("{:#04x}", wrong->expected), std::format("{:#04x}", wrong->actual));
            return true;
        }
        at += size;
    }
    return true;
}

void DmaCheck::check_end(const Observation& entry, const Timeline& before) {
    const RingView::Chain* chain = before.rings.chain(entry.address, entry.guest);
    const std::uint32_t value = entry.value & ~NO_EFFECT;
    if (value != entry.value) {
        fail(entry, "QUE-04", std::format("end of {}", chain_name(entry.address, entry.guest)),
             "with its effect, because no queue was forced", "without one");
        return;
    }
    if (value == std::to_underlying(DmaStep::index) &&
        entry.address < before.rings.queues().size() &&
        std::ranges::contains(before.rings.queues()[entry.address].ending, entry.guest)) {
        return;
    }
    if (chain == nullptr || value > std::to_underlying(DmaStep::index) ||
        !chain->operation(static_cast<DmaStep>(value)) ||
        chain->is_over(static_cast<DmaStep>(value))) {
        fail(entry, "DEV-10", std::format("end of {}", chain_name(entry.address, entry.guest)),
             "once, for an operation that has begun", std::format("step {}", entry.value));
        return;
    }
    const auto step = static_cast<DmaStep>(value);
    if (const auto due = before.rings.visible_ns(*chain, step); due && entry.time_ns != *due) {
        fail(entry, "DEV-10",
             std::format("end of {} of {}", name(step), chain_name(entry.address, entry.guest)),
             std::format("at {} ns", *due), std::format("at {} ns", entry.time_ns));
    }
}

/// Behind the used index the buffers belong to the driver again.
void DmaCheck::check_buffers(const Observation& entry, const RingView::Chain& chain) {
    for (const RingView::Piece& piece : chain.pieces) {
        if (const auto wrong = compare(*chain.memory, piece.address, piece.after)) {
            fail(entry, "DEV-12",
                 std::format("byte at {:#x} of {}", wrong->address,
                             chain_name(chain.queue, chain.number)),
                 std::format("{:#04x}", wrong->expected), std::format("{:#04x}", wrong->actual));
            return;
        }
    }
}

void DmaCheck::check_used_ring(const Observation& entry, const RingView::UsedRing& ring,
                               const Timeline& before) {
    // What becomes visible at the time of this entry may already be in the ring.
    RingView::Bytes expected = ring.bytes;
    const auto leave_out = [&](std::uint64_t address, std::size_t size) {
        if (const auto shown = ring.memory->find(address, size)) {
            std::ranges::copy(*shown, std::as_writable_bytes(std::span{expected})
                                          .subspan(address - ring.address, size)
                                          .begin());
        }
    };
    const RingView::Queue& queue = before.rings.queues().at(ring.queue);
    for (const RingView::Chain& chain : queue.chains) {
        if (before.rings.visible_ns(chain, DmaStep::element) == entry.time_ns) {
            leave_out(queue.rings.used_element(chain.used), 8);
        }
        if (before.rings.visible_ns(chain, DmaStep::index) == entry.time_ns) {
            leave_out(queue.rings.used + 2, 2);
        }
    }
    if (const auto wrong = compare(*ring.memory, ring.address, expected)) {
        const std::uint64_t offset = wrong->address - ring.address;
        fail(entry, offset < 2 ? "RNG-06" : "DEV-12",
             std::format("byte {} of the used ring of queue {}", offset, ring.queue),
             std::format("{:#04x}", wrong->expected), std::format("{:#04x}", wrong->actual));
    }
}

// CHK-NOTIFY

namespace {

/// COA-01: a queue with coalescing off reports every chain at once.
bool reports_at_once(const Timeline& before, std::uint32_t queue) {
    if (before.rings.queues().at(queue).direction == Direction::control) {
        return true;
    }
    const std::uint32_t offset = SET_COALESCING + (queue * SET_COALESCING_STRIDE);
    return before.device.settings().active(offset + SET_MAX_PACKETS) == 0 ||
           before.device.settings().active(offset + SET_MAX_USECS) == 0;
}

}  // namespace

void NotifyCheck::pass_time(const Observation& at, const Timeline& before) {
    if (is_later(at, before)) {
        check_settled(at, before);
    }
}

void NotifyCheck::observe(const Observation& entry, const Timeline& before) {
    if (!before.rings.followed()) {
        return;
    }
    pass_time(entry, before);
    if (entry.kind != Observed::available_flags || entry.address >= before.rings.queues().size()) {
        return;
    }
    sampled();
    const auto& queue = before.rings.queues()[entry.address];
    const std::uint16_t shown = before.rings.memory()->load16(queue.rings.available);
    const bool behind =
        queue.report.time_ns == entry.time_ns && queue.report.used > queue.report.flag_reads;
    if (!behind) {
        fail(entry, "RNG-03", std::format("read of avail.flags of queue {}", entry.address),
             "behind a used index", "without one");
    } else if (entry.value != shown) {
        fail(entry, "RNG-03", std::format("avail.flags of queue {}", entry.address),
             std::to_string(shown), std::to_string(entry.value));
    }
}

void NotifyCheck::check_settled(const Observation& entry, const Timeline& before) {
    for (const std::uint32_t queue : spec::SetBits{before.rings.busy()}) {
        const auto& report = before.rings.queues()[queue].report;
        if (report.time_ns != before.rings.now_ns() || !reports_at_once(before, queue)) {
            continue;
        }
        if (report.flag_reads != report.used) {
            fail(entry, "COA-01", std::format("reads of avail.flags of queue {}", queue),
                 std::format("{}, one for each used chain", report.used),
                 std::to_string(report.flag_reads));
        } else if (report.notified != report.allowed) {
            fail(entry, "RNG-03", std::format("notifications of queue {}", queue),
                 std::to_string(report.allowed), std::to_string(report.notified));
        }
    }
}

}  // namespace nic::checks
