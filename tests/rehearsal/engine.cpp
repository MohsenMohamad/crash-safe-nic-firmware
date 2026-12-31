#include "engine.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <tuple>
#include <utility>
#include <vector>

#include "host/checks/spec.hpp"
#include "host/reference/ring.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"

namespace rehearsal {

namespace spec = nic::checks::spec;
using nic::DmaStep;
using nic::Observed;
using nic::reference::Cause;
using nic::reference::Counter;
using nic::reference::Direction;
using nic::reference::End;
using nic::reference::Look;

namespace {

constexpr std::array kSteps = {DmaStep::data, DmaStep::status, DmaStep::element, DmaStep::index};

nic::reference::Rings rings_of(const nic::RingSetup& ring) {
    return {.descriptors = ring.descriptors,
            .available = ring.available,
            .used = ring.used,
            .size = ring.size};
}

std::array<std::uint8_t, 8> little_endian(std::uint64_t value) {
    std::array<std::uint8_t, 8> bytes{};
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        bytes.at(i) = static_cast<std::uint8_t>(value >> (8 * i));
    }
    return bytes;
}

}  // namespace

std::uint64_t Engine::Chain::frame_bytes() const {
    if (frame) {
        return bytes.size();
    }
    return end == End::completed ? 0 : transmit_length(content);
}

std::uint32_t Engine::Chain::used_length() const {
    return nic::reference::used_length(end, frame_bytes());
}

Engine::Engine(const spec::Numbers& numbers, const nic::PowerOn& options, const Habits& habits,
               Surroundings& card)
    : numbers_{numbers},
      timing_{options.timing},
      wire_{options.wire},
      habits_{habits},
      random_{habits.seed},
      card_{&card},
      memory_{std::make_shared<const std::vector<nic::GuestRegion>>()},
      queues_(numbers.queues()),
      counters_{numbers.queues()} {
    for (std::uint32_t queue = 0; queue < numbers.queues(); ++queue) {
        queues_[queue].direction = nic::reference::direction_of(queue, numbers.pairs);
    }
}

// Calls of the test bench

void Engine::set_memory(std::span<const nic::GuestRegion> regions) {
    memory_ = std::make_shared<const std::vector<nic::GuestRegion>>(regions.begin(), regions.end());
}

void Engine::set_ring(std::uint32_t queue, const nic::RingSetup& ring) {
    // RESUME keeps the indices, so a new base counts at the next START.
    queues_.at(queue).ring = ring;
}

void Engine::ring_doorbell(std::uint32_t queue) {
    const Queue& rung = queues_.at(queue);
    if (has("deaf to doorbells")) {
        return;
    }
    if (rung.direction != Direction::receive) {
        look(queue);
    } else if (has("M-60") && rung.state == spec::kRun) {
        if (const Look found = examine(rung); found.cause != Cause::none) {
            fail(queue, found.cause);
        }
    }
}

std::uint16_t Engine::next_fetch(std::uint32_t queue) const {
    const Queue& at = queues_.at(queue);
    const std::uint16_t next = at.state == spec::kDisabled ? at.ring.base : at.next;
    return static_cast<std::uint16_t>(next + (has("wrong next index") ? 1 : 0));
}

void Engine::finish_dma(std::uint64_t chain, DmaStep step) {
    for (Queue& queue : queues_) {
        for (Chain& open : queue.chains) {
            if (auto& operation = open.operations.at(std::to_underlying(step));
                open.number == chain && operation && !operation->over) {
                operation->end_ns = card_->now_ns();
                in_finish_ = takes("look behind finish_dma");
                return;
            }
        }
    }
    for (Fenced& fenced : fenced_) {
        if (fenced.chain.number == chain && fenced.step == step) {
            fenced.end_ns = card_->now_ns();
            return;
        }
    }
    card_->record(Observed::fault, 0, 0, 0);
}

void Engine::expire_coalescing(std::uint32_t queue) {
    if (timer_ns(queue) != kNever) {
        queues_.at(queue).expired_ns = card_->now_ns();
    }
}

// What the rest of the card tells

/// TBL-02, for every queue in any order.
void Engine::settings_changed() {
    const bool backwards = maybe();
    for (std::uint32_t i = 0; i < numbers_.queues(); ++i) {
        const std::uint32_t queue = backwards ? numbers_.queues() - 1 - i : i;
        const Queue& at = queues_[queue];
        if (at.unreported != 0 && (at.state == spec::kRun || at.state == spec::kError) &&
            !has("M-13") && (enough(queue) || timer_ns(queue) <= card_->now_ns())) {
            report(queue, view(*memory_).load16(at.ring.available));
        }
    }
}

void Engine::run(std::uint32_t queue, bool resumes) {
    Queue& started = queues_.at(queue);
    started.state = spec::kRun;
    started.error = 0;
    if (!resumes || has("RESUME like START")) {
        started.next = started.ring.base;
        started.used = view(*memory_).load16(started.ring.used + 2);
    }
    if (!resumes || !has("M-61")) {
        started.bucket.fill(card_->now_ns());
        started.throttled = false;
    }
    if (has("M-10")) {
        return;
    }
    if (started.direction != Direction::receive) {
        look(queue);
    } else if (has("M-45")) {
        if (auto found = examine(started); found.chain) {
            card_->record(Observed::available_index, queue,
                          view(*memory_).load16(started.ring.available + 2), 0);
            fetch(queue, std::move(*found.chain));
        }
    }
}

/// Leaves RUN or ERROR. What the queue has read of a waiting chain is dropped.
void Engine::leave(std::uint32_t queue, std::uint32_t state) {
    Queue& left = queues_.at(queue);
    left.state = state;
    left.held.reset();
    left.link_at_limiter.reset();
    left.looks_later = false;
}

void Engine::stop(std::uint32_t queue) {
    leave(queue, spec::kStopping);
    halt(queue, true);
}

void Engine::abort(std::uint32_t queue) {
    leave(queue, spec::kAborting);
    discard_idle(queue);
    halt(queue, true);
}

void Engine::release(std::uint32_t queue) { queues_.at(queue).state = spec::kDisabled; }

void Engine::force(std::uint32_t queue) {
    Queue& forced = queues_.at(queue);
    // An operation that waited for an earlier one ends at once. The entries have no order.
    const bool ends_first = takes("ends ahead of the discards");
    for (const Chain& chain : forced.chains) {
        for (const DmaStep step : kSteps) {
            const auto& operation = chain.operation(step);
            if (!operation || operation->over) {
                continue;
            }
            if (ends_first && operation->end_ns <= card_->now_ns()) {
                card_->record(Observed::dma_end, queue, std::to_underlying(step) | nic::NO_EFFECT,
                              chain.number);
            } else {
                fenced_.push_back(
                    {.queue = queue, .chain = chain, .step = step, .end_ns = operation->end_ns});
            }
        }
    }
    while (!forced.chains.empty()) {
        discard(queue, forced.chains.front().number);
    }
    // HALTED is the state of the command itself, so this is no second change.
    settle_halted(queue);
    forced.state = spec::kHalted;
}

/// COA-05, then HALTED, as soon as nothing is in flight.
bool Engine::settle_halted(std::uint32_t queue) {
    Queue& left = queues_.at(queue);
    if ((left.state != spec::kStopping && left.state != spec::kAborting) || !left.chains.empty()) {
        return false;
    }
    const bool forgotten = has("M-02") || (has("M-49") && left.state == spec::kAborting);
    if (std::exchange(left.unreported, 0) != 0 &&
        (!card_->reset_requested() || has("late notification")) && !forgotten) {
        report(queue, view(*memory_).load16(left.ring.available));
    }
    left.state = spec::kHalted;
    return true;
}

/// A change of its own, also at the command that has made it (QUE-01).
void Engine::halt(std::uint32_t queue, bool at_command) {
    if (!settle_halted(queue)) {
        return;
    }
    std::vector<Surroundings::Level> levels;
    if (!at_command || maybe()) {
        levels.push_back({.offset = REG_QUEUE_BASE + (queue * REG_QUEUE_STRIDE) + REG_Q_STATE,
                          .value = spec::kHalted});
    }
    if (!at_command || !has("HALTED is no change")) {
        card_->queue_changed(queue, levels);
    }
}

void Engine::discard(std::uint32_t queue, std::uint64_t number) {
    Queue& at = queues_.at(queue);
    const auto found = std::ranges::find(at.chains, number, &Chain::number);
    const Chain gone = std::move(*found);
    at.chains.erase(found);
    if (!has(at.direction == Direction::control ? "M-11" : "discarded chains are lost")) {
        at.next = std::min(at.next, gone.index, [&](std::uint16_t one, std::uint16_t other) {
            return static_cast<std::uint16_t>(one - other) >= 0x8000U;
        });
    }
    if (at.direction != Direction::control && !has("discard not counted")) {
        counters_.add(gone.frame ? Counter::rx_discard : Counter::tx_discard);
    }
    if (!has("silent discard")) {
        card_->record(Observed::discard, queue, 0, gone.number);
    }
    if (gone.frame) {
        card_->record(Observed::frame_end, *gone.frame,
                      nic::DROP_BASE + std::to_underlying(Counter::rx_discard), 0);
        if (!has("M-39")) {
            card_->release(*gone.frame);
        }
    }
}

void Engine::discard_idle(std::uint32_t queue) {
    std::vector<std::uint64_t> idle;
    for (const Chain& chain : queues_.at(queue).chains) {
        const bool works = std::ranges::any_of(
            chain.operations, [](const auto& operation) { return operation && !operation->over; });
        if (!works && !on_the_wire(chain)) {
            idle.push_back(chain.number);
        }
    }
    if (maybe()) {
        std::ranges::reverse(idle);
    }
    for (const std::uint64_t number : idle) {
        discard(queue, number);
    }
}

/// The end of an operation behind FORCE.
void Engine::end_fenced(const Due& due) {
    const auto found = std::ranges::find_if(fenced_, [&](const Fenced& fenced) {
        return fenced.chain.number == due.chain && fenced.step == due.step;
    });
    const Fenced ended = std::move(*found);
    fenced_.erase(found);
    if (has("M-03") && ended.step == DmaStep::data && ended.chain.frame) {
        write_buffers(due.queue, ended.chain, nic::reference::received_bytes(ended.chain.bytes));
    }
    card_->record(
        Observed::dma_end, due.queue,
        std::to_underlying(ended.step) | (has("late end without mark") ? 0 : nic::NO_EFFECT),
        ended.chain.number);
}

void Engine::set_rate(std::uint32_t queue, std::uint32_t kbit) {
    Queue& set = queues_.at(queue);
    set.rate = kbit;
    set.bucket.set_rate(card_->now_ns(), kbit);
}

void Engine::set_burst(std::uint32_t queue, std::uint32_t bytes) {
    Queue& set = queues_.at(queue);
    set.burst = bytes;
    if (!has("M-58")) {
        set.bucket.set_depth(card_->now_ns(), bytes);
    }
}

void Engine::clear_throttled(std::uint32_t queue) {
    // A frame that is held at the clear is held behind it too, also if STOP follows.
    queues_.at(queue).throttled = queues_.at(queue).held.has_value();
}

void Engine::deliver(std::uint32_t frame, std::uint32_t outcome, std::vector<std::uint8_t> bytes) {
    if (outcome >= nic::DROP_BASE) {
        counters_.add(static_cast<Counter>(outcome - nic::DROP_BASE));
        card_->release(frame);
        return;
    }
    const std::uint32_t queue = 2 * outcome;
    const Queue& selected = queues_.at(queue);
    const auto drop = [&](Counter counter) {
        counters_.add(counter);
        card_->record(Observed::frame_end, frame, nic::DROP_BASE + std::to_underlying(counter), 0);
        card_->release(frame);
    };
    if (selected.state != spec::kRun || card_->reset_requested()) {
        drop(has("M-63") && selected.state == spec::kRun ? Counter::rx_no_buffer
                                                         : Counter::rx_queue);
        return;
    }
    Look found = examine(selected);
    card_->record(Observed::available_index, queue,
                  view(*memory_).load16(selected.ring.available + 2), 0);
    if (found.cause != Cause::none) {
        fail(queue, found.cause);
        drop(Counter::rx_ring_error);
        return;
    }
    if (!found.chain) {
        drop(Counter::rx_no_buffer);
        return;
    }
    Chain& chain = fetch(queue, std::move(*found.chain));
    chain.frame = frame;
    chain.bytes = std::move(bytes);
    chain.end = end_of_receive(chain.content, chain.bytes.size());
    if (chain.end == End::delivered) {
        begin(queue, chain, DmaStep::data);
    } else {
        chain.worked = true;
        return_chains(queue);
    }
}

void Engine::complete_command(std::uint8_t status) {
    auto& chains = queues_.back().chains;
    if (!chains.empty()) {
        chains.front().status = status;
        begin(numbers_.queues() - 1, chains.front(), DmaStep::status);
    }
}

bool Engine::all_disabled() const {
    return std::ranges::all_of(queues_,
                               [](const Queue& queue) { return queue.state == spec::kDisabled; });
}

bool Engine::holds(std::uint32_t frame) const {
    return std::ranges::any_of(queues_, [&](const Queue& queue) {
        return std::ranges::contains(queue.chains, std::optional{frame}, &Chain::frame);
    });
}

std::uint32_t Engine::age_us(const Queue& queue) const {
    std::uint64_t oldest = card_->now_ns();
    for (const Chain& chain : queue.chains) {
        for (const auto& operation : chain.operations) {
            if (operation && !operation->over) {
                oldest = std::min(oldest, operation->begin_ns);
            }
        }
        const auto& data = chain.operation(DmaStep::data);
        if (has("M-48") && queue.direction == Direction::control && data) {
            oldest = std::min(oldest, data->begin_ns);
        }
    }
    return static_cast<std::uint32_t>((card_->now_ns() - oldest) / spec::kNsPerUs);
}

std::optional<std::uint32_t> Engine::register_value(std::uint32_t queue,
                                                    std::uint32_t offset) const {
    const Queue& at = queues_.at(queue);
    switch (offset) {
        case REG_Q_STATE:
            return at.state;
        case REG_Q_INFLIGHT:
            return static_cast<std::uint32_t>(at.chains.size());
        case REG_Q_ERR:
            return at.error;
        case REG_Q_RATE:
            return at.rate;
        case REG_Q_BURST:
            return at.burst;
        case REG_Q_BYTES:
            return counters_.bytes(queue);
        case REG_Q_THROTTLED:
            return at.throttled || at.held ? 1 : 0;
        case REG_Q_AGE_US:
            return age_us(at);
        default:
            return std::nullopt;
    }
}

// Rings

nic::reference::Memory Engine::view(const std::vector<nic::GuestRegion>& regions) {
    std::vector<nic::reference::Region> shown;
    shown.reserve(regions.size());
    for (const nic::GuestRegion& region : regions) {
        shown.push_back({.address = region.address, .bytes = region.bytes});
    }
    return nic::reference::Memory{std::move(shown)};
}

/// The answer of the reference, unless a defect is planted.
Look Engine::examine(const Queue& queue) const {
    const auto memory = view(*memory_);
    const auto rings = rings_of(queue.ring);
    if (has("M-05") && memory.load16(rings.available + 2) < queue.next) {
        // The difference without a wrap is far above the size.
        return {.cause = Cause::pending_count, .chain = {}};
    }
    Look found = look_at(memory, rings, queue.direction, queue.next);
    if (has("M-21") && found.chain &&
        found.chain->readable.size() + found.chain->writable.size() == rings.size) {
        return {.cause = Cause::chain_length, .chain = {}};
    }
    return found;
}

/// DEV-07
std::size_t Engine::places_of(const Queue& queue) const {
    const std::size_t more = has("one place more") ? 1 : 0;
    if (queue.direction != Direction::transmit) {
        return 1 + more;
    }
    return (numbers_.pairs == 2 ? 2 : 8) + more;
}

void Engine::look(std::uint32_t queue) {
    Queue& at = queues_.at(queue);
    const std::size_t places = places_of(at);
    if (has("a look while a frame waits")) {
        at.held.reset();
    }
    at.looks_later = false;
    bool read = false;
    const bool stopped = card_->reset_requested() && !has("fetch behind a reset") && !has("M-31");
    while (at.state == spec::kRun && !stopped && at.chains.size() < places) {
        // What the queue has read of a waiting frame counts until its fetch.
        if (!at.held && (!read || maybe())) {
            card_->record(Observed::available_index, queue,
                          view(*memory_).load16(at.ring.available + 2), 0);
            read = true;
        }
        Look found =
            at.held ? Look{.cause = Cause::none, .chain = std::exchange(at.held, {})} : examine(at);
        if (found.cause != Cause::none) {
            fail(queue, found.cause);
            return;
        }
        if (!found.chain) {
            return;
        }
        at.link_at_limiter = at.link_at_limiter.value_or(card_->link_up());
        const bool wrong_length = at.direction == Direction::transmit &&
                                  end_of_transmit(*found.chain, true) == End::tx_length;
        if (at.direction == Direction::transmit && (!wrong_length || has("M-46")) &&
            !passes_limiter(at, transmit_length(*found.chain))) {
            at.held = std::move(found.chain);
            return;
        }
        Chain& chain = fetch(queue, std::move(*found.chain));
        if (wrong_length) {
            chain.end = End::tx_length;
            chain.worked = true;
            return_chains(queue);
        } else {
            begin(queue, chain, DmaStep::data);
        }
    }
}

/// A frame that has to wait stays in the ring, and the queue keeps what it has read.
bool Engine::passes_limiter(Queue& queue, std::uint64_t bytes) {
    if (has("no limiter")) {
        return true;
    }
    if (!queue.bucket.passes(card_->now_ns(), bytes)) {
        queue.throttled = true;
        return false;
    }
    queue.bucket.take(card_->now_ns(), bytes);
    return true;
}

void Engine::fail(std::uint32_t queue, Cause cause) {
    Queue& failed = queues_.at(queue);
    failed.state = spec::kError;
    failed.error = std::to_underlying(cause);
    const std::uint32_t base = REG_QUEUE_BASE + (queue * REG_QUEUE_STRIDE);
    std::vector<Surroundings::Level> levels = {{.offset = base + REG_Q_STATE, .value = 5},
                                               {.offset = base + REG_Q_ERR, .value = failed.error}};
    if (maybe()) {
        std::swap(levels.front(), levels.back());
    }
    card_->queue_changed(queue, levels);
}

Engine::Chain& Engine::fetch(std::uint32_t queue, nic::reference::Chain content) {
    Queue& at = queues_.at(queue);
    Chain chain;
    chain.number = next_chain_++;
    chain.content = std::move(content);
    chain.memory = memory_;
    chain.link_at_limiter = at.link_at_limiter.value_or(card_->link_up());
    at.link_at_limiter.reset();
    chain.index = at.next;
    if (at.direction == Direction::transmit) {
        chain.end = End::sent;
        counters_.add(Counter::tx_fetched);
    }
    ++at.next;
    card_->record(Observed::fetch, queue, chain.content.head, chain.number);
    return at.chains.emplace_back(std::move(chain));
}

// DMA

void Engine::begin(std::uint32_t queue, Chain& chain, DmaStep step) {
    const std::uint64_t latency = timing_ != nullptr
                                      ? timing_->latency_ns(queue, chain.number, step)
                                      : nic::DmaTiming::DEFAULT_NS;
    const std::uint64_t now_ns = card_->now_ns();
    chain.operations.at(std::to_underlying(step)) = {
        .begin_ns = now_ns,
        .end_ns = latency == nic::DmaTiming::STUCK
                      ? kNever
                      : now_ns + latency - (has("early end") ? 100 : 0),
        .over = false};
    card_->record(Observed::dma_begin, queue, std::to_underlying(step), chain.number);
}

void Engine::write(std::uint32_t queue, const Chain& chain, std::uint64_t to,
                   std::span<const std::uint8_t> bytes) {
    for (const nic::GuestRegion& region : *chain.memory) {
        if (to >= region.address && to - region.address < region.bytes.size()) {
            const auto place = region.bytes.subspan(to - region.address, bytes.size());
            std::ranges::copy(std::as_bytes(bytes), place.begin());
            break;
        }
    }
    card_->record(Observed::guest_write, queue, static_cast<std::uint32_t>(bytes.size()), to);
}

/// One entry for each buffer, or for buffers that follow each other.
void Engine::write_buffers(std::uint32_t queue, const Chain& chain,
                           std::span<const std::uint8_t> bytes) {
    std::vector<nic::reference::Buffer> places;
    std::size_t left = bytes.size();
    const bool merges = maybe();
    for (const nic::reference::Buffer& buffer : chain.content.writable) {
        const auto size = static_cast<std::uint32_t>(std::min<std::size_t>(left, buffer.length));
        left -= size;
        if (size == 0) {
            continue;
        }
        if (merges && !places.empty() &&
            places.back().address + places.back().length == buffer.address) {
            places.back().length += size;
        } else {
            places.push_back({.address = buffer.address, .length = size});
        }
    }
    for (const nic::reference::Buffer& place : places) {
        write(queue, chain, place.address, bytes.first(place.length));
        bytes = bytes.subspan(place.length);
    }
}

void Engine::end_operation(std::uint32_t queue, Chain& chain, DmaStep step) {
    Queue& at = queues_.at(queue);
    if (auto& operation = chain.operations.at(std::to_underlying(step)); operation) {
        operation->over = true;
    }
    if (at.state == spec::kAborting) {
        end_aborted(queue, chain, step);
        return;
    }
    const bool mark_first = maybe();
    const auto mark = [&](bool first) {
        if (first == mark_first) {
            card_->record(Observed::dma_end, queue, std::to_underlying(step), chain.number);
        }
    };
    mark(true);
    switch (step) {
        case DmaStep::data:
            if (at.direction == Direction::receive) {
                Bytes bytes = nic::reference::received_bytes(chain.bytes);
                if (has("M-19")) {
                    bytes[10] = 0;
                }
                write_buffers(queue, chain, bytes);
                chain.worked = true;
                mark(false);
                return_chains(queue);
            } else if (at.direction == Direction::transmit) {
                chain.bytes = gather(view(*chain.memory), chain.content,
                                     nic::reference::kHeaderBytes, nic::reference::kLongestFrame);
                mark(false);
                choose_frames(queue);
            } else {
                mark(false);
                card_->fill_slot(
                    gather(view(*chain.memory), chain.content, 0, chain.content.readable_bytes()));
            }
            break;
        case DmaStep::status:
            write_buffers(queue, chain, std::span{&chain.status, 1});
            chain.worked = true;
            mark(false);
            return_chains(queue);
            break;
        case DmaStep::element: {
            const auto rings = rings_of(at.ring);
            const auto bytes =
                little_endian(chain.content.head | (std::uint64_t{chain.used_length()} << 32U));
            write(queue, chain, rings.used_element(at.used), bytes);
            card_->record(Observed::used_element, queue, rings.slot(at.used), chain.number);
            mark(false);
            break;
        }
        case DmaStep::index: {
            const std::uint16_t flags = view(*memory_).load16(at.ring.available);
            const auto bytes = little_endian(static_cast<std::uint16_t>(at.used + 1));
            write(queue, chain, at.ring.used + 2, std::span{bytes}.first(2));
            ++at.used;
            card_->record(Observed::used_index, queue, at.used, chain.number);
            mark(false);
            count_used(queue, flags);
            end_chain(queue);
            break;
        }
    }
}

/// In ABORTING bytes can still arrive, and nothing is returned.
void Engine::end_aborted(std::uint32_t queue, const Chain& chain, DmaStep step) {
    const bool returns = step == DmaStep::element || step == DmaStep::index;
    if (step == DmaStep::data && chain.frame) {
        write_buffers(queue, chain, nic::reference::received_bytes(chain.bytes));
    } else if (step == DmaStep::status) {
        write_buffers(queue, chain, std::span{&chain.status, 1});
    }
    card_->record(Observed::dma_end, queue,
                  std::to_underlying(step) | (returns ? nic::NO_EFFECT : 0), chain.number);
    discard_idle(queue);
    halt(queue, false);
}

bool Engine::enough(std::uint32_t queue) const {
    const auto setting = card_->coalescing(queue);
    if (has("M-29") && setting.packets == 0 && setting.usecs != 0) {
        return false;
    }
    if (setting.packets == 0 || setting.usecs == 0) {
        return true;
    }
    return queues_.at(queue).unreported >= setting.packets + (has("one chain more") ? 1 : 0);
}

/// When the coalescing timer is due.
std::uint64_t Engine::timer_ns(std::uint32_t queue) const {
    const Queue& at = queues_.at(queue);
    if (at.stale_ns != kNever) {
        return at.stale_ns;
    }
    const auto setting = card_->coalescing(queue);
    const bool runs = at.state == spec::kRun || at.state == spec::kError ||
                      (at.state == spec::kStopping && has("M-53"));
    if (!runs || at.unreported == 0 || setting.usecs == 0 ||
        (setting.packets == 0 && !has("M-29"))) {
        return kNever;
    }
    std::uint64_t time = std::uint64_t{setting.usecs} * spec::kNsPerUs;
    if (has("a time of 32 bits")) {
        time = static_cast<std::uint32_t>(time);
    }
    return std::min(at.first_used_ns + time, at.expired_ns);
}

/// A used index is visible.
void Engine::count_used(std::uint32_t queue, std::uint16_t flags_before) {
    Queue& at = queues_.at(queue);
    if (++at.unreported == 1 || has("time from the last chain")) {
        at.first_used_ns = card_->now_ns();
        at.expired_ns = kNever;
    }
    const bool counts =
        at.state != spec::kStopping || has("notification for each chain") || has("M-53");
    if (counts && enough(queue)) {
        report(queue, flags_before);
    }
}

/// A notification is due.
void Engine::report(std::uint32_t queue, std::uint16_t flags_before) {
    Queue& at = queues_.at(queue);
    const bool withheld = (view(*memory_).load16(at.ring.available) & 1U) != 0;
    at.stale_ns = kNever;
    if (has("M-01") && at.unreported != 0) {
        const std::uint64_t timer = timer_ns(queue);
        at.stale_ns = timer > card_->now_ns() ? timer : kNever;
    }
    if (has("M-54") && withheld) {
        at.first_used_ns = std::max(at.first_used_ns, card_->now_ns() - 1);
    } else {
        at.unreported = 0;
    }
    if (habits_.card_coalesces() && takes("late read of the flags")) {
        ++at.late_reads;
    } else {
        read_flags(queue, flags_before);
    }
}

void Engine::read_flags(std::uint32_t queue, std::uint16_t flags_before) {
    if (has("M-66")) {
        card_->record(Observed::notify, queue, 0, 0);
        return;
    }
    const std::uint16_t flags =
        has("M-17") ? flags_before : view(*memory_).load16(queues_.at(queue).ring.available);
    card_->record(Observed::available_flags, queue, flags, 0);
    if ((flags & 1U) == 0) {
        card_->record(Observed::notify, queue, 0, 0);
    }
}

/// The used index is visible.
void Engine::end_chain(std::uint32_t queue) {
    Queue& at = queues_.at(queue);
    const Chain ended = std::move(at.chains.front());
    at.chains.pop_front();
    counters_.end(queue, ended.end, ended.frame_bytes());
    if (ended.frame) {
        if (has("M-14") && ended.end == End::buffer_size) {
            counters_.add(Counter::rx_delivered);
        }
        const std::uint32_t outcome =
            ended.end == End::delivered
                ? queue
                : nic::DROP_BASE + std::to_underlying(Counter::rx_buffer_size);
        card_->record(Observed::frame_end, *ended.frame, outcome, 0);
        card_->release(*ended.frame);
    }
    if (at.direction != Direction::receive && in_finish_) {
        at.looks_later = true;
    } else if (at.direction != Direction::receive) {
        look(queue);
    }
    halt(queue, false);
}

/// Element and index begin behind steps 5 and 6, in the order of the chains.
void Engine::return_chains(std::uint32_t queue) {
    for (Chain& chain : queues_.at(queue).chains) {
        if (chain.operation(DmaStep::index)) {
            continue;
        }
        if (!chain.worked) {
            return;
        }
        begin(queue, chain, DmaStep::element);
        begin(queue, chain, DmaStep::index);
    }
}

// Wire

/// Decides about the frames whose turn has come, by the link state of this moment.
void Engine::choose_frames(std::uint32_t queue) {
    for (Chain& chain : queues_.at(queue).chains) {
        if (chain.worked) {
            continue;
        }
        const auto& data = chain.operation(DmaStep::data);
        if (chain.ready || !data || !data->over) {
            break;
        }
        if (has("M-62") ? chain.link_at_limiter : card_->link_up()) {
            chain.ready = true;
            break;
        }
        chain.end = End::tx_link;
        chain.worked = true;
    }
    return_chains(queue);
}

void Engine::start_wire() {
    std::uint32_t ready = 0;
    for (std::uint32_t queue = 0; queue < numbers_.queues(); ++queue) {
        ready |= std::ranges::any_of(queues_[queue].chains, &Chain::ready) ? 1U << queue : 0U;
    }
    const std::uint32_t queue =
        nic::reference::next_on_the_wire(ready, has("M-47") ? std::nullopt : last_served_);
    const Chain& chain = *std::ranges::find_if(queues_.at(queue).chains, &Chain::ready);
    const std::uint64_t time = nic::reference::wire_ns(chain.frame_bytes(), card_->link_rate()) +
                               (has("slow wire") ? 1 : 0);
    sending_ = {.queue = queue,
                .chain = chain.number,
                .end_ns = card_->now_ns() + time,
                .bytes = chain.bytes};
    last_served_ = queue;
}

void Engine::frame_left() {
    if (!sending_) {
        return;
    }
    const Sending left = *sending_;
    sending_.reset();
    if (wire_ != nullptr) {
        wire_->sent(card_->now_ns(), std::as_bytes(std::span{left.bytes}));
    }
    card_->record(Observed::frame_sent, left.queue, static_cast<std::uint32_t>(left.bytes.size()),
                  left.chain);
    // FORCE may have discarded the chain already.
    auto& chains = queues_.at(left.queue).chains;
    const auto chain = std::ranges::find(chains, left.chain, &Chain::number);
    if (chain == chains.end()) {
        return;
    }
    chain->ready = false;
    chain->worked = true;
    if (queues_.at(left.queue).state == spec::kAborting) {
        discard_idle(left.queue);
        halt(left.queue, false);
        return;
    }
    choose_frames(left.queue);
}

// Time

Engine::Due Engine::earlier(const Due& a, const Due& b) {
    return std::tie(b.time_ns, b.kind) < std::tie(a.time_ns, a.kind) ? b : a;
}

Engine::Due Engine::next_of(std::uint32_t queue) const {
    const Queue& at = queues_[queue];
    const std::uint64_t now_ns = card_->now_ns();
    Due next = next_operation(queue);
    if (at.looks_later && !in_finish_) {
        next = earlier(next, {.time_ns = now_ns, .kind = Kind::limiter, .queue = queue});
    }
    if (const std::uint64_t due = at.late_reads != 0 ? now_ns : timer_ns(queue); due != kNever) {
        next = earlier(
            next, {.time_ns = std::max(due, now_ns), .kind = Kind::coalescing, .queue = queue});
    }
    // A reset leaves a frame that waits where it is.
    if (at.held && !card_->reset_requested()) {
        const auto passes = at.bucket.passes_at(now_ns, transmit_length(*at.held));
        next = earlier(next, {.time_ns = passes ? *passes + (has("late limiter") ? 1 : 0) : kNever,
                              .kind = Kind::limiter,
                              .queue = queue});
    }
    return next;
}

Engine::Due Engine::next_due() const {
    Due next;
    bool ready = false;
    for (std::uint32_t queue = 0; queue < numbers_.queues(); ++queue) {
        next = earlier(next, next_of(queue));
        ready |= std::ranges::any_of(queues_[queue].chains, &Chain::ready);
    }
    for (const Fenced& fenced : fenced_) {
        next = earlier(
            next,
            {.time_ns = fenced.end_ns == kNever ? kNever : std::max(fenced.end_ns, card_->now_ns()),
             .kind = Kind::operation,
             .queue = fenced.queue,
             .chain = fenced.chain.number,
             .step = fenced.step,
             .fenced = true});
    }
    if (sending_) {
        next = earlier(next, {.time_ns = sending_->end_ns, .kind = Kind::left});
    } else if (ready) {
        next = earlier(next, {.time_ns = card_->now_ns(), .kind = Kind::wire});
    }
    if (has("timer before the used index")) {
        for (std::uint32_t queue = 0; queue < numbers_.queues(); ++queue) {
            if (const std::uint64_t due = timer_ns(queue); due != kNever && due <= next.time_ns) {
                next = {.time_ns = due, .kind = Kind::coalescing, .queue = queue};
            }
        }
    }
    return next;
}

Engine::Due Engine::next_operation(std::uint32_t queue) const {
    Due next;
    // Of the returns only the oldest one can become visible.
    bool returns = true;
    for (const Chain& chain : queues_[queue].chains) {
        for (const DmaStep step : kSteps) {
            const auto& operation = chain.operation(step);
            const bool of_return = step == DmaStep::element || step == DmaStep::index;
            if (!operation || operation->over || (of_return && !returns)) {
                continue;
            }
            returns = returns && (!of_return || has("M-65"));
            const std::uint64_t time_ns = std::max(operation->end_ns, card_->now_ns());
            if (time_ns < next.time_ns) {
                next = {.time_ns = time_ns,
                        .kind = Kind::operation,
                        .queue = queue,
                        .chain = chain.number,
                        .step = step};
            }
        }
    }
    return next;
}

void Engine::apply(const Due& due) {
    switch (due.kind) {
        case Kind::operation:
            if (due.fenced) {
                end_fenced(due);
                break;
            }
            end_operation(
                due.queue,
                *std::ranges::find(queues_.at(due.queue).chains, due.chain, &Chain::number),
                due.step);
            break;
        case Kind::left:
            frame_left();
            break;
        case Kind::wire:
            start_wire();
            break;
        case Kind::limiter:
            look(due.queue);
            break;
        case Kind::coalescing:
            if (queues_.at(due.queue).late_reads != 0) {
                --queues_[due.queue].late_reads;
                read_flags(due.queue, 0);
            } else {
                report(due.queue, 0);
            }
            break;
    }
}

}  // namespace rehearsal
