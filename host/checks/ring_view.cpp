#include "host/checks/ring_view.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "host/checks/device_view.hpp"
#include "host/checks/host_view.hpp"
#include "host/checks/spec.hpp"
#include "host/reference/coalescing.hpp"
#include "host/reference/ring.hpp"
#include "host/reference/settings.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/settings.h"
#include "interface/testbench.hpp"

namespace nic::checks {
namespace {

using reference::Counter;
using reference::Direction;
using reference::End;

/// DEV-07
constexpr std::size_t kTransmitPlaces = 8;
constexpr std::size_t kSmallTransmitPlaces = 2;
constexpr std::size_t kControlPlaces = 1;

std::uint64_t after(std::uint64_t begin_ns, std::uint64_t latency_ns) {
    return latency_ns == DmaTiming::STUCK ? latency_ns : begin_ns + latency_ns;
}

/// Whether `index` comes before `next`, modulo 2^16.
bool is_earlier(std::uint16_t index, std::uint16_t next) {
    return static_cast<std::uint16_t>(index - next) >= 0x8000U;
}

/// Counts the frame that has found no chain.
Counter counter_of(RingView::Finding finding) {
    switch (finding) {
        case RingView::Finding::no_buffer:
            return Counter::rx_no_buffer;
        case RingView::Finding::ring_error:
            return Counter::rx_ring_error;
        default:
            return Counter::rx_queue;
    }
}

/// The device has read an available index that shows the next chain.
bool covers_next(const RingView::Queue& queue) { return queue.seen && *queue.seen != queue.next; }

}  // namespace

std::uint64_t RingView::Chain::frame_bytes() const {
    if (frame) {
        return frame->bytes.size();
    }
    return end == End::completed ? 0 : reference::transmit_length(content);
}

std::uint32_t RingView::Chain::outcome() const {
    return end == End::delivered ? queue : DROP_BASE + std::to_underlying(Counter::rx_buffer_size);
}

std::uint32_t RingView::Chain::used_length() const {
    return end ? reference::used_length(*end, frame_bytes()) : 0;
}

RingView::RingView(const spec::Numbers& numbers, std::uint32_t part, std::uint32_t card_part)
    : numbers_{numbers},
      followed_{part >= 1},
      coalesces_{card_part >= 3},
      memory_{std::make_shared<const reference::Memory>(std::vector<reference::Region>{})},
      queues_(numbers.queues()),
      counters_{numbers.queues()} {
    for (std::uint32_t queue = 0; queue < numbers.queues(); ++queue) {
        queues_[queue].direction = reference::direction_of(queue, numbers.pairs);
    }
}

// What the test tells

void RingView::set_memory(std::span<const GuestRegion> regions) {
    std::vector<reference::Region> shown;
    for (const GuestRegion& region : regions) {
        shown.push_back({.address = region.address, .bytes = region.bytes});
    }
    memory_ = std::make_shared<const reference::Memory>(std::move(shown));
}

void RingView::ring_doorbell(std::uint32_t queue, const DeviceView& device) {
    Queue& rung = queues_.at(queue);
    if (rung.direction != Direction::receive && device.queue_state(queue) == spec::kRun) {
        rung.announced = memory_->load16(rung.rings.available + 2);
        note_busy();
    }
    ++changes_;
}

void RingView::latency(std::uint64_t chain, DmaStep step, std::uint64_t latency_ns) {
    for (Queue& queue : queues_) {
        for (Chain& open : queue.chains) {
            if (auto& operation = open.operations.at(std::to_underlying(step));
                open.number == chain && operation) {
                operation->own_end_ns = after(operation->begin_ns, latency_ns);
                return;
            }
        }
    }
    latencies_[{chain, step}] = latency_ns;
}

void RingView::finish_dma(std::uint64_t chain, DmaStep step, const DeviceView& device) {
    for (std::uint32_t queue = 0; queue < queues_.size(); ++queue) {
        if (std::as_const(*this).chain(queue, chain) != nullptr && throttled(queue, device) != 1U) {
            finished_ |= 1U << queue;
        }
    }
    const auto finish = [&](Chain& open) {
        if (auto& operation = open.operations.at(std::to_underlying(step));
            open.number == chain && operation) {
            operation->own_end_ns = now_ns_;
        }
    };
    for (Queue& queue : queues_) {
        std::ranges::for_each(queue.chains, finish);
        std::ranges::for_each(queue.discarded, finish);
    }
}

void RingView::expire_coalescing(std::uint32_t queue, const DeviceView& device) {
    if (timer_due_ns(queue, device)) {
        queues_[queue].unreported.expire(now_ns_, coalescing(queue, device));
    }
}

// What follows

const RingView::Chain* RingView::chain(std::uint32_t queue, std::uint64_t number) const {
    if (queue >= queues_.size()) {
        return nullptr;
    }
    const auto& chains = queues_[queue].chains;
    const auto found = std::ranges::find(chains, number, &Chain::number);
    return found == chains.end() ? nullptr : &*found;
}

const RingView::Chain* RingView::discarded(std::uint32_t queue, std::uint64_t number) const {
    if (queue >= queues_.size()) {
        return nullptr;
    }
    const auto& chains = queues_[queue].discarded;
    const auto found = std::ranges::find(chains, number, &Chain::number);
    return found == chains.end() ? nullptr : &*found;
}

RingView::Chain* RingView::chain(std::uint32_t queue, std::uint64_t number) {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast): the object is not const here
    return const_cast<Chain*>(std::as_const(*this).chain(queue, number));
}

reference::Look RingView::look(std::uint32_t queue) const {
    const Queue& at = queues_.at(queue);
    if (at.rings.size == 0) {
        return {};
    }
    if (at.waiting) {
        return {.cause = reference::Cause::none, .chain = at.waiting};
    }
    // The chains of frames that wait for their fetch at this moment come first.
    const auto taken = std::ranges::count(at.frames, Finding::chain, &Frame::finding);
    return look_at(*memory_, at.rings, at.direction, static_cast<std::uint16_t>(at.next + taken));
}

std::size_t RingView::places(std::uint32_t queue) const {
    if (queues_.at(queue).direction == Direction::control) {
        return kControlPlaces;
    }
    return numbers_.pairs == spec::numbers(Profile::small).pairs ? kSmallTransmitPlaces
                                                                 : kTransmitPlaces;
}

bool RingView::fetches(std::uint32_t queue, const DeviceView& device) {
    return device.queue_state(queue) == spec::kRun && !device.reset_requested();
}

bool RingView::must_look(std::uint32_t queue, const DeviceView& device) const {
    const Queue& at = queues_.at(queue);
    return (at.waiting || (at.announced && at.announced != at.next)) &&
           at.direction != Direction::receive && at.chains.size() < places(queue) &&
           fetches(queue, device);
}

std::optional<std::uint64_t> RingView::passes_at(std::uint32_t queue,
                                                 const reference::Chain& chain) const {
    const Queue& at = queues_.at(queue);
    if (at.direction != Direction::transmit || end_of_transmit(chain, true) == End::tx_length) {
        return now_ns_;
    }
    return at.bucket.passes_at(now_ns_, transmit_length(chain));
}

bool RingView::held(std::uint32_t queue, const DeviceView& device) const {
    if (!must_look(queue, device)) {
        return false;
    }
    const auto found = look(queue);
    return found.chain && passes_at(queue, *found.chain) != now_ns_;
}

std::optional<std::uint64_t> RingView::visible_ns(const Chain& chain, DmaStep step) const {
    const auto& own = chain.operation(step);
    if (!own) {
        return std::nullopt;
    }
    if (step == DmaStep::data || step == DmaStep::status) {
        return own->own_end_ns;
    }
    const Queue& queue = queues_.at(chain.queue);
    std::uint64_t visible = queue.last_used_ns;
    for (const Chain& each : queue.chains) {
        for (const DmaStep part : {DmaStep::element, DmaStep::index}) {
            const auto& operation = each.operation(part);
            if (!operation || !operation->own_end_ns) {
                return std::nullopt;
            }
            visible = std::max(visible, operation->end_ns.value_or(*operation->own_end_ns));
            if (each.number == chain.number && part == step) {
                return visible;
            }
        }
    }
    return std::nullopt;
}

std::optional<std::uint64_t> RingView::discard_ns(const Chain& chain) const {
    const Queue& queue = queues_.at(chain.queue);
    std::uint64_t last = queue.left_ns;
    if (queue.leaving == Leaving::force) {
        return last;
    }
    if (queue.leaving != Leaving::abort) {
        return std::nullopt;
    }
    for (const DmaStep step : {DmaStep::data, DmaStep::status, DmaStep::element, DmaStep::index}) {
        if (const auto& operation = chain.operation(step); operation) {
            const auto end = operation->end_ns ? operation->end_ns : visible_ns(chain, step);
            if (!end) {
                return std::nullopt;
            }
            last = std::max(last, *end);
        }
    }
    const bool on_the_wire = sending_ && sending_->chain == chain.number && !chain.left_ns;
    return std::max(last, on_the_wire ? sending_->end_ns : chain.left_ns.value_or(0));
}

reference::Coalescing RingView::coalescing(std::uint32_t queue, const DeviceView& device) const {
    if (!coalesces_ || queues_.at(queue).direction == Direction::control) {
        return {};
    }
    const std::uint32_t offset = SET_COALESCING + (queue * SET_COALESCING_STRIDE);
    return {.packets = device.settings().active(offset + SET_MAX_PACKETS).value_or(0),
            .usecs = device.settings().active(offset + SET_MAX_USECS).value_or(0)};
}

std::optional<std::uint64_t> RingView::timer_due_ns(std::uint32_t queue,
                                                    const DeviceView& device) const {
    const Queue& at = queues_.at(queue);
    return at.leaving == Leaving::none ? at.unreported.due_ns(coalescing(queue, device))
                                       : std::nullopt;
}

std::optional<RingView::Bytes> RingView::arriving_command() const {
    const auto& chains = queues_.back().chains;
    if (chains.empty() || queues_.back().leaving == Leaving::abort) {
        return std::nullopt;
    }
    const auto& data = chains.front().operation(DmaStep::data);
    if (!data || data->end_ns) {
        return std::nullopt;
    }
    const reference::Chain& content = chains.front().content;
    if (content.readable_bytes() < 2) {
        // A wrong card has fetched a chain without class and command, which CHK-CHAIN reports.
        return std::nullopt;
    }
    return gather(*chains.front().memory, content, 0, content.readable_bytes());
}

std::optional<RingView::Sending> RingView::next_sending(const DeviceView& device) const {
    std::uint32_t ready = 0;
    for (const std::uint32_t queue : spec::SetBits{busy_}) {
        ready |= std::ranges::any_of(queues_[queue].chains, &Chain::ready) ? 1U << queue : 0U;
    }
    if (ready == 0) {
        return std::nullopt;
    }
    const std::uint32_t queue = reference::next_on_the_wire(ready, last_served_);
    const auto next = std::ranges::find_if(queues_[queue].chains, &Chain::ready);
    const std::uint32_t rate =
        device.value(spec::reg(REG_LINK_RATE), now_ns_).value_or(numbers_.link_rate_kbit);
    return Sending{.queue = queue,
                   .chain = next->number,
                   .end_ns = now_ns_ + reference::wire_ns(next->frame_bytes(), rate)};
}

std::optional<std::uint32_t> RingView::value(std::uint32_t address, std::uint64_t time_ns,
                                             const DeviceView& device) const {
    if (!followed_) {
        return std::nullopt;
    }
    if (const std::uint32_t first = spec::reg(spec::kCounters);
        address >= first && address < first + (4 * reference::kCounters)) {
        return counters_.value(static_cast<Counter>((address - first) / 4));
    }
    const auto found = spec::queue_register(address, numbers_.queues());
    if (!found) {
        return std::nullopt;
    }
    const QueueValues values = queue_values(found->queue, time_ns, device);
    switch (found->offset) {
        case REG_Q_INFLIGHT:
            return values.in_flight;
        case REG_Q_BYTES:
            return values.bytes;
        case REG_Q_AGE_US:
            return values.age_us;
        case REG_Q_THROTTLED:
            return values.throttled;
        default:
            return std::nullopt;
    }
}

std::optional<std::uint32_t> RingView::throttled(std::uint32_t queue,
                                                 const DeviceView& device) const {
    if (queues_[queue].direction != Direction::transmit) {
        return std::nullopt;
    }
    if (queues_[queue].throttled || held(queue, device)) {
        return 1;
    }
    // The device may have seen a chain without a doorbell, but only if it has read an index that
    // covers it (DEV-11).
    const Queue& at = queues_[queue];
    const bool open = fetches(queue, device) && !must_look(queue, device) && covers_next(at) &&
                      look(queue).chain.has_value();
    return open ? std::nullopt : std::optional{0U};
}

std::optional<std::uint64_t> RingView::oldest_begin_ns(std::uint32_t queue) const {
    std::optional<std::uint64_t> oldest;
    for (const Chain& chain : queues_.at(queue).chains) {
        for (const auto& operation : chain.operations) {
            if (operation && !operation->end_ns) {
                oldest = std::min(oldest.value_or(operation->begin_ns), operation->begin_ns);
            }
        }
    }
    return oldest;
}

RingView::QueueValues RingView::queue_values(std::uint32_t queue, std::uint64_t time_ns,
                                             const DeviceView& device) const {
    const Queue& at = queues_[queue];
    const std::uint64_t age_ns = time_ns - oldest_begin_ns(queue).value_or(time_ns);
    return {.in_flight = static_cast<std::uint32_t>(at.chains.size()),
            .bytes = counters_.bytes(queue),
            .age_us = static_cast<std::uint32_t>(age_ns / spec::kNsPerUs),
            .throttled = throttled(queue, device)};
}

// The entries

void RingView::settle(const DeviceView& device) {
    sending_ = sending(device);
    for (const std::uint32_t queue : spec::SetBits{busy_}) {
        if (must_look(queue, device)) {
            note_waiting(queue, device);
        }
    }
}

/// The device has looked at the next chain, and the limiter holds it.
void RingView::note_waiting(std::uint32_t queue, const DeviceView& device) {
    Queue& at = queues_[queue];
    if (at.direction != Direction::transmit || at.waiting || !fetches(queue, device) ||
        at.chains.size() >= places(queue)) {
        return;
    }
    if (const auto found = look(queue); found.chain && passes_at(queue, *found.chain) != now_ns_) {
        at.waiting = found.chain;
        at.throttled = true;
    }
}

void RingView::advance(std::uint64_t now_ns, const DeviceView& device) {
    if (now_ns <= now_ns_) {
        return;
    }
    settle(device);
    now_ns_ = now_ns;
    finished_ = 0;
    for (const std::uint32_t queue : spec::SetBits{busy_}) {
        // What FORCE has fenced can still end, and a frame on the wire leaves.
        std::erase_if(queues_[queue].discarded, [&](const Chain& chain) {
            const bool on_wire = sending_ && sending_->chain == chain.number;
            const bool ended = std::ranges::all_of(chain.operations, [](const auto& operation) {
                return !operation || operation->end_ns;
            });
            return !chain.forced || (ended && !on_wire);
        });
        // A notification that has not come is judged once and then given up.
        if (const auto due = timer_due_ns(queue, device); due && *due < now_ns) {
            queues_[queue].unreported.report();
        }
    }
}

void RingView::apply(const Observation& entry, const DeviceView& device, const HostView& host) {
    if (!followed_) {
        return;
    }
    advance(entry.time_ns, device);
    switch (entry.kind) {
        case Observed::read:
            settle(device);
            return;
        case Observed::write:
            settle(device);
            write(entry, device);
            return;
        case Observed::level:
            settle(device);
            level(entry);
            break;
        case Observed::classify_begin:
            counters_.add(Counter::rx_received);
            ++changes_;
            break;
        case Observed::classify_end:
            select(entry, device, host);
            break;
        case Observed::available_index:
            if (entry.address < queues_.size()) {
                queues_[entry.address].seen = static_cast<std::uint16_t>(entry.value);
                if (covers_next(queues_[entry.address])) {
                    note_waiting(entry.address, device);
                }
            }
            break;
        case Observed::fetch:
            fetch(entry, device);
            break;
        case Observed::dma_begin:
            begin(entry);
            break;
        case Observed::dma_end:
            end(entry, device);
            break;
        case Observed::guest_write:
        case Observed::used_element:
        case Observed::available_flags:
        case Observed::notify:
            report(entry, device);
            break;
        case Observed::used_index:
            end_chain(entry, device);
            break;
        case Observed::discard:
            discard(entry, device);
            break;
        case Observed::frame_sent:
            if (Chain* sent = chain(entry.address, entry.guest); sent != nullptr) {
                sent->ready = false;
                sent->left_ns = entry.time_ns;
                sent->worked = true;
                choose_frames(entry.address, device);
            }
            last_served_ = entry.address;
            sending_.reset();
            break;
        case Observed::frame_end:
            end_frame(entry);
            break;
        default:
            return;
    }
    note_busy();
}

void RingView::note_busy() {
    busy_ = 0;
    for (std::uint32_t queue = 0; queue < queues_.size(); ++queue) {
        const Queue& at = queues_[queue];
        const bool busy = !at.chains.empty() || !at.frames.empty() || !at.ending.empty() ||
                          (at.announced && at.announced != at.next) || at.waiting ||
                          at.found_error || at.told_error || at.report.time_ns == now_ns_ ||
                          at.leaving != Leaving::none || at.halted_ns == now_ns_ ||
                          at.unreported.number() != 0 || !at.discarded.empty();
        busy_ |= busy ? 1U << queue : 0U;
    }
}

void RingView::write(const Observation& entry, const DeviceView& device) {
    ++changes_;
    if (const auto taken = device.accepted(entry)) {
        switch (taken->command) {
            case spec::kStopQueue:
                leave(taken->queue, Leaving::finish, device);
                break;
            case spec::kAbortQueue:
                leave(taken->queue, Leaving::abort, device);
                break;
            case spec::kForceQueue:
                leave(taken->queue, Leaving::force, device);
                break;
            case spec::kReleaseQueue:
                break;
            default:
                run(taken->queue, taken->command == spec::kResumeQueue);
                break;
        }
        note_busy();
        return;
    }
    if (device.completes_command(entry)) {
        complete_command(entry);
        return;
    }
    if (coalesces_ && device.commits(entry)) {
        change_coalescing(device);
        note_busy();
        return;
    }
    const auto written = spec::queue_register(entry.address, numbers_.queues());
    if (!written) {
        return;
    }
    Queue& queue = queues_[written->queue];
    if (written->offset == REG_Q_RATE) {
        queue.bucket.set_rate(entry.time_ns, entry.value);
    } else if (written->offset == REG_Q_BURST) {
        queue.bucket.set_depth(entry.time_ns, entry.value);
    } else if (written->offset == REG_Q_THROTTLED && (entry.value & 1U) != 0) {
        queue.throttled = queue.waiting.has_value();
    }
}

/// TBL-02: the bank that COMMIT makes active is the one that the window shows before it.
void RingView::change_coalescing(const DeviceView& device) {
    for (const std::uint32_t queue : spec::SetBits{busy_}) {
        Queue& at = queues_[queue];
        if (at.leaving != Leaving::none || at.direction == Direction::control) {
            continue;
        }
        const std::uint32_t offset = SET_COALESCING + (queue * SET_COALESCING_STRIDE);
        const reference::Coalescing setting{
            .packets = device.settings().window(offset + SET_MAX_PACKETS).value_or(0),
            .usecs = device.settings().window(offset + SET_MAX_USECS).value_or(0)};
        if (const auto reason = at.unreported.change(now_ns_, setting)) {
            Report& now = report_of_now(at);
            ++now.due;
            now.reason = *reason;
        }
    }
}

void RingView::level(const Observation& entry) {
    ++changes_;
    const auto told = spec::queue_register(entry.address, numbers_.queues());
    if (!told) {
        return;
    }
    auto& error = queues_[told->queue].told_error;
    if (told->offset == REG_Q_ERR) {
        error = {entry.time_ns, entry.value};
    } else if (told->offset == REG_Q_STATE && entry.value == spec::kError &&
               (!error || error->first != entry.time_ns)) {
        error = {entry.time_ns, 0};
    }
}

/// START, or RESUME with the indices that the queue has kept.
void RingView::run(std::uint32_t queue, bool resumes) {
    Queue& started = queues_[queue];
    const RingSetup setup = started.setup.value_or(RingSetup{});
    started.rings = {.descriptors = setup.descriptors,
                     .available = setup.available,
                     .used = setup.used,
                     .size = setup.size};
    if (!resumes) {
        started.next = setup.base;
        started.used = memory_->load16(setup.used + 2);
    }
    started.new_base = false;
    started.seen.reset();
    started.announced.reset();
    started.waiting.reset();
    if (started.direction != Direction::receive) {
        started.announced = memory_->load16(setup.available + 2);
    }
    started.chains.clear();
    started.frames.clear();
    started.bucket.fill(now_ns_);
    started.throttled = false;
    started.found_error.reset();
    started.told_error.reset();
    started.unreported = {};
    remember_used_ring(queue);
}

/// STOP, ABORT and FORCE.
void RingView::leave(std::uint32_t queue, Leaving how, const DeviceView& device) {
    Queue& at = queues_[queue];
    at.leaving = how;
    at.left_ns = now_ns_;
    at.halted_ns.reset();
    at.announced.reset();
    at.waiting.reset();
    note_halted(queue, device);
}

/// COA-05: a queue that leaves notifies once, when its last chain has gone.
void RingView::note_halted(std::uint32_t queue, const DeviceView& device) {
    Queue& at = queues_[queue];
    if (at.leaving == Leaving::none || !at.chains.empty()) {
        return;
    }
    if (at.unreported.report() != 0 && !device.reset_requested()) {
        Report& now = report_of_now(at);
        ++now.due;
        now.reason = reference::Unreported::Reason::halted;
    }
    at.leaving = Leaving::none;
    at.halted_ns = now_ns_;
}

RingView::Report& RingView::report_of_now(Queue& queue) const {
    if (queue.report.time_ns != now_ns_) {
        queue.report = {.time_ns = now_ns_};
    }
    return queue.report;
}

void RingView::discard(const Observation& entry, const DeviceView& device) {
    ++changes_;
    if (entry.address >= queues_.size()) {
        return;
    }
    Queue& queue = queues_[entry.address];
    const auto found = std::ranges::find(queue.chains, entry.guest, &Chain::number);
    if (found == queue.chains.end()) {
        return;
    }
    // The latency of an operation that waits for another one is over already.
    for (const DmaStep step : {DmaStep::element, DmaStep::index}) {
        auto& operation = found->operations.at(std::to_underlying(step));
        if (operation && !operation->end_ns && queue.leaving != Leaving::force) {
            operation->own_end_ns = visible_ns(*found, step);
        }
    }
    Chain gone = std::move(*found);
    queue.chains.erase(found);
    gone.forced = queue.leaving == Leaving::force;
    gone.discarded_ns = now_ns_;
    if (gone.operation(DmaStep::index)) {
        queue.last_used_ns = now_ns_;
    }
    if (queue.direction != Direction::control) {
        counters_.add(gone.frame ? Counter::rx_discard : Counter::tx_discard);
    }
    if (gone.frame && !gone.frame_ended) {
        outcomes_.push_back({.frame = gone.frame->number,
                             .value = DROP_BASE + std::to_underlying(Counter::rx_discard),
                             .time_ns = entry.time_ns});
    }
    // QUE-07: RESUME begins with the oldest discarded chain.
    if (is_earlier(gone.index, queue.next)) {
        queue.next = gone.index;
    }
    queue.discarded.push_back(std::move(gone));
    note_halted(entry.address, device);
}

void RingView::remember_used_ring(std::uint32_t queue) {
    // A ring in an old memory table is of interest as long as a chain writes to it.
    std::erase_if(used_rings_, [&](const UsedRing& ring) {
        return ring.queue == queue &&
               std::ranges::none_of(queues_[queue].chains,
                                    [&](const Chain& open) { return open.memory == ring.memory; });
    });
    if (std::ranges::any_of(used_rings_, [&](const UsedRing& ring) {
            return ring.queue == queue && ring.memory == memory_;
        })) {
        return;
    }
    const reference::Rings& rings = queues_[queue].rings;
    UsedRing ring{.queue = queue, .memory = memory_, .address = rings.used, .bytes = {}};
    if (const auto bytes = memory_->find(rings.used, rings.used_bytes())) {
        ring.bytes.resize(bytes->size());
        std::ranges::copy(*bytes, std::as_writable_bytes(std::span{ring.bytes}).begin());
    }
    used_rings_.push_back(std::move(ring));
}

/// The end of a classification that names a queue pair.
void RingView::select(const Observation& entry, const DeviceView& device, const HostView& host) {
    ++changes_;
    if (entry.value >= DROP_BASE) {
        if (const std::uint32_t reason = entry.value - DROP_BASE; reason < reference::kCounters) {
            counters_.add(static_cast<Counter>(reason));
        }
        return;
    }
    const std::uint32_t queue = 2 * entry.value;
    if (queue >= queues_.size()) {
        return;
    }
    Frame frame{.number = entry.address, .queue = queue, .generation = 0, .bytes = {}};
    if (const auto told = host.frames().find(entry.address); told != host.frames().end()) {
        frame.bytes = told->second.bytes;
        frame.generation = told->second.generation.value_or(0);
    }
    Queue& selected = queues_[queue];
    const bool failed = selected.found_error && selected.found_error->first == entry.time_ns;
    // The device may tell the state of this moment first.
    const bool told = selected.told_error && selected.told_error->first == entry.time_ns &&
                      !device.reset_requested();
    if ((!fetches(queue, device) && !told) || failed) {
        frame.finding = Finding::not_running;
    } else if (const auto found = look(queue); found.cause != reference::Cause::none) {
        frame.finding = Finding::ring_error;
        frame.cause = found.cause;
        selected.found_error = {entry.time_ns, found.cause};
    } else if (!found.chain) {
        frame.finding = Finding::no_buffer;
    }
    selected.frames.push_back(std::move(frame));
}

void RingView::fetch(const Observation& entry, const DeviceView& device) {
    ++changes_;
    next_chain_ = entry.guest + 1;
    if (entry.address >= queues_.size()) {
        return;
    }
    Queue& queue = queues_[entry.address];
    Chain chain;
    chain.number = entry.guest;
    chain.queue = entry.address;
    chain.memory = memory_;
    const auto waiting = std::ranges::find(queue.frames, Finding::chain, &Frame::finding);
    if (waiting != queue.frames.end()) {
        chain.frame = std::move(*waiting);
        queue.frames.erase(waiting);
    }
    if (queue.waiting) {
        chain.content = std::move(*queue.waiting);
        queue.waiting.reset();
    } else if (auto found = look_at(*memory_, queue.rings, queue.direction, queue.next);
               found.chain) {
        chain.content = std::move(*found.chain);
    }
    chain.index = queue.next;
    chain.used = static_cast<std::uint16_t>(queue.used + queue.chains.size());
    switch (queue.direction) {
        case Direction::receive:
            chain.end = end_of_receive(chain.content, chain.frame_bytes());
            break;
        case Direction::transmit:
            counters_.add(Counter::tx_fetched);
            if (end_of_transmit(chain.content, true) == End::tx_length) {
                chain.end = End::tx_length;
            } else {
                queue.bucket.take(entry.time_ns, chain.frame_bytes());
            }
            break;
        case Direction::control:
            chain.end = End::completed;
            break;
    }
    chain.worked = !chain.has_data();
    add_pieces(chain);
    if (queue.announced == queue.next) {
        ++*queue.announced;
    }
    ++queue.next;
    queue.chains.push_back(std::move(chain));
    remember_used_ring(entry.address);
    choose_frames(entry.address, device);
    if (covers_next(queue)) {
        note_waiting(entry.address, device);
    }
}

void RingView::add_pieces(Chain& chain) {
    const Bytes written =
        chain.frame && chain.has_data() ? reference::received_bytes(chain.frame->bytes) : Bytes{};
    std::span<const std::uint8_t> left{written};
    const auto add = [&](const reference::Buffer& buffer, bool writable) {
        const auto bytes = chain.memory->find(buffer.address, buffer.length);
        if (buffer.length == 0 || !bytes) {
            return;
        }
        Piece piece{.address = buffer.address, .after = Bytes(bytes->size())};
        std::ranges::copy(*bytes, std::as_writable_bytes(std::span{piece.after}).begin());
        if (writable) {
            const auto part = left.first(std::min<std::size_t>(left.size(), buffer.length));
            std::ranges::copy(part, piece.after.begin());
            piece.touched = part.size();
            left = left.subspan(part.size());
        }
        chain.pieces.push_back(std::move(piece));
    };
    // The writable ones come first, so the status byte is the first of the first piece.
    for (const reference::Buffer& buffer : chain.content.writable) {
        add(buffer, true);
    }
    for (const reference::Buffer& buffer : chain.content.readable) {
        add(buffer, false);
    }
}

void RingView::complete_command(const Observation& entry) {
    auto& chains = queues_.back().chains;
    if (!chains.empty() && !chains.front().pieces.empty()) {
        Piece& status = chains.front().pieces.front();
        status.after.front() = static_cast<std::uint8_t>(entry.value >> 16U);
        status.touched = 1;
    }
}

void RingView::begin(const Observation& entry) {
    ++changes_;
    Chain* begun = chain(entry.address, entry.guest);
    if (begun == nullptr || entry.value > std::to_underlying(DmaStep::index)) {
        return;
    }
    Operation operation;
    operation.begin_ns = entry.time_ns;
    if (const auto told = latencies_.find({entry.guest, static_cast<DmaStep>(entry.value)});
        told != latencies_.end()) {
        operation.own_end_ns = after(entry.time_ns, told->second);
        latencies_.erase(told);
    }
    begun->operations.at(entry.value) = operation;
}

void RingView::end(const Observation& entry, const DeviceView& device) {
    ++changes_;
    if (entry.address < queues_.size()) {
        std::erase(queues_[entry.address].ending, entry.guest);
    }
    const std::uint32_t value = entry.value & ~NO_EFFECT;
    if (entry.address >= queues_.size() || value > std::to_underlying(DmaStep::index)) {
        return;
    }
    const auto note_end = [&](Chain& ended) {
        if (auto& operation = ended.operations.at(value); operation) {
            operation->end_ns = entry.time_ns;
            operation->without_effect = value != entry.value;
        }
    };
    Queue& queue = queues_[entry.address];
    Chain* ended = chain(entry.address, entry.guest);
    if (ended == nullptr) {
        for (Chain& gone : queue.discarded) {
            if (gone.number == entry.guest) {
                note_end(gone);
            }
        }
        return;
    }
    note_end(*ended);
    const auto step = static_cast<DmaStep>(value);
    // Nothing follows in ABORTING, and nothing behind FORCE.
    if (!ended->operation(step) || queue.leaving == Leaving::abort ||
        queue.leaving == Leaving::force) {
        return;
    }
    const Direction direction = queue.direction;
    if (step == DmaStep::status) {
        ended->worked = true;
    } else if (step == DmaStep::data) {
        if (direction == Direction::receive) {
            ended->worked = true;
        } else if (direction == Direction::transmit) {
            ended->bytes = gather(*ended->memory, ended->content, reference::kHeaderBytes,
                                  reference::kLongestFrame);
            choose_frames(entry.address, device);
        }
    }
}

/// Decides about the frames whose turn it is, by the link state of this moment (BEH-04).
void RingView::choose_frames(std::uint32_t queue, const DeviceView& device) {
    const bool link_up = (device.value(spec::reg(REG_LINK_STATE), now_ns_).value_or(0) & 1U) != 0;
    if (queues_[queue].direction != Direction::transmit ||
        queues_[queue].leaving == Leaving::abort) {
        return;
    }
    for (Chain& chain : queues_[queue].chains) {
        if (chain.worked) {
            continue;
        }
        const auto& data = chain.operation(DmaStep::data);
        if (chain.ready || !data || !data->end_ns) {
            return;
        }
        chain.end = end_of_transmit(chain.content, link_up);
        chain.ready = chain.end == End::sent;
        chain.worked = !chain.ready;
        if (chain.ready) {
            // The turn of the next frame comes when this one has left.
            return;
        }
    }
}

void RingView::write_used(std::uint32_t queue, const Chain& chain, std::size_t offset,
                          std::uint64_t value, std::size_t size) {
    for (UsedRing& ring : used_rings_) {
        if (ring.queue == queue && ring.memory == chain.memory &&
            offset + size <= ring.bytes.size()) {
            for (std::size_t i = 0; i < size; ++i) {
                ring.bytes[offset + i] = static_cast<std::uint8_t>(value >> (8 * i));
            }
        }
    }
}

/// The bytes belong to one operation of a chain in flight, or of one that ABORT discarded.
void RingView::count_written(Queue& queue, const Observation& entry) {
    const auto writes = [&](Chain& open) {
        for (const DmaStep step : {DmaStep::data, DmaStep::status}) {
            auto& operation = open.operations.at(std::to_underlying(step));
            const bool now = operation && !open.forced &&
                             operation->end_ns.value_or(entry.time_ns) == entry.time_ns;
            if (now && std::ranges::any_of(open.pieces, [&](const Piece& piece) {
                    return entry.guest >= piece.address &&
                           entry.guest - piece.address < piece.touched;
                })) {
                operation->written += entry.value;
                return true;
            }
        }
        return false;
    };
    if (std::ranges::none_of(queue.chains, writes)) {
        std::ranges::any_of(queue.discarded, writes);
    }
}

void RingView::report(const Observation& entry, const DeviceView& device) {
    if (entry.address >= queues_.size()) {
        return;
    }
    Queue& queue = queues_[entry.address];
    if (entry.kind == Observed::used_element) {
        if (Chain* returned = chain(entry.address, entry.guest); returned != nullptr) {
            returned->returned = true;
            write_used(entry.address, *returned,
                       4 + (std::size_t{8} * queue.rings.slot(returned->used)),
                       returned->content.head | (std::uint64_t{returned->used_length()} << 32U), 8);
        }
        return;
    }
    if (entry.kind == Observed::guest_write) {
        count_written(queue, entry);
        return;
    }
    Report& now = report_of_now(queue);
    if (entry.kind == Observed::available_flags) {
        // The timer is due at this time, and the device takes it now.
        if (const auto due = timer_due_ns(entry.address, device);
            due == now_ns_ && now.flag_reads == now.due) {
            queue.unreported.report();
            ++now.due;
            now.reason = reference::Unreported::Reason::time;
        }
        ++now.flag_reads;
        now.allowed += (entry.value & 1U) == 0 ? 1U : 0U;
    } else {
        ++now.notified;
    }
}

void RingView::end_chain(const Observation& entry, const DeviceView& device) {
    ++changes_;
    if (entry.address >= queues_.size() || queues_[entry.address].chains.empty()) {
        return;
    }
    Queue& queue = queues_[entry.address];
    const Chain& returned = queue.chains.front();
    write_used(entry.address, returned, 2, static_cast<std::uint16_t>(returned.used + 1), 2);
    if (returned.end) {
        counters_.end(entry.address, *returned.end, returned.frame_bytes());
    }
    if (returned.frame && !returned.frame_ended) {
        outcomes_.push_back({.frame = returned.frame->number,
                             .value = returned.outcome(),
                             .time_ns = entry.time_ns});
    }
    queue.used = static_cast<std::uint16_t>(returned.used + 1);
    queue.last_used_ns = entry.time_ns;
    ++report_of_now(queue).used;
    if (queue.leaving != Leaving::none) {
        queue.unreported.use_quietly(now_ns_);
    } else if (const auto reason =
                   queue.unreported.use(now_ns_, coalescing(entry.address, device))) {
        ++queue.report.due;
        queue.report.reason = *reason;
    }
    if (const auto& index = returned.operation(DmaStep::index); index && !index->end_ns) {
        queue.ending.push_back(returned.number);
    }
    queue.chains.pop_front();
    note_halted(entry.address, device);
}

void RingView::end_frame(const Observation& entry) {
    ++changes_;
    std::erase_if(outcomes_,
                  [&](const Outcome& outcome) { return outcome.frame == entry.address; });
    for (Queue& queue : queues_) {
        const auto found = std::ranges::find(queue.frames, entry.address, &Frame::number);
        if (found != queue.frames.end()) {
            if (found->finding != Finding::chain) {
                counters_.add(counter_of(found->finding));
            }
            queue.frames.erase(found);
            return;
        }
        for (Chain& chain : queue.chains) {
            chain.frame_ended |= chain.frame && chain.frame->number == entry.address;
        }
    }
}

}  // namespace nic::checks
