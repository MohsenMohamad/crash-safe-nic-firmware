#include "host/random/tests/stand_in_queues.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include "host/checks/spec.hpp"
#include "host/random/operation.hpp"
#include "host/random/tests/stand_in.hpp"
#include "host/reference/ring.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"

namespace nic::random {
namespace {

namespace spec = checks::spec;
using reference::Cause;
using reference::Counter;
using reference::Direction;
using reference::End;

template <std::size_t Size>
std::array<std::uint8_t, Size> little_endian(std::uint64_t value) {
    std::array<std::uint8_t, Size> bytes{};
    for (std::uint8_t& byte : bytes) {
        byte = static_cast<std::uint8_t>(value);
        value >>= 8U;
    }
    return bytes;
}

}  // namespace

StandInQueues::StandInQueues(const spec::Numbers& numbers, const PowerOn& options, Flaw flaw,
                             Surroundings& card)
    : numbers_{numbers},
      flaw_{flaw},
      card_{&card},
      timing_{options.timing},
      wire_{options.wire},
      queues_(numbers.queues()),
      counters_{numbers.queues()} {}

bool StandInQueues::runs(const Queue& queue) const {
    return queue.state == spec::kRun && !card_->reset_requested();
}

std::uint32_t StandInQueues::number(const Queue& queue) const {
    return static_cast<std::uint32_t>(&queue - queues_.data());
}

std::size_t StandInQueues::places(std::uint32_t queue) const {
    if (direction(queue) == Direction::control) {
        return 1;
    }
    return numbers_.pairs == spec::numbers(Profile::small).pairs ? 2 : 8;
}

void StandInQueues::record(Observed kind, std::uint32_t address, std::uint32_t value,
                           std::uint64_t guest) {
    card_->record({.address = address, .value = value, .kind = kind, .guest = guest});
}

void StandInQueues::level(std::uint32_t queue, std::uint32_t offset, std::uint32_t value) {
    record(Observed::level, spec::queue_reg(queue, offset), value);
}

void StandInQueues::write_guest(const Memory& memory, std::uint32_t queue, std::uint64_t place,
                                std::span<const std::uint8_t> bytes) {
    if (bytes.empty()) {
        return;
    }
    for (const GuestRegion& region : memory.regions) {
        if (place >= region.address && place - region.address < region.bytes.size()) {
            std::ranges::copy(std::as_bytes(bytes),
                              region.bytes.subspan(place - region.address).begin());
        }
    }
    record(Observed::guest_write, queue, static_cast<std::uint32_t>(bytes.size()), place);
}

StandInQueues::Saved StandInQueues::save() const {
    return {.memory = memory_,
            .queues = queues_,
            .counters = counters_,
            .next_chain = next_chain_,
            .sending = sending_,
            .last_served = last_served_,
            .wire_must_look = wire_must_look_};
}

void StandInQueues::restore(const Saved& saved) {
    memory_ = saved.memory;
    queues_ = saved.queues;
    counters_ = saved.counters;
    next_chain_ = saved.next_chain;
    sending_ = saved.sending;
    last_served_ = saved.last_served;
    wire_must_look_ = saved.wire_must_look;
}

// The host

void StandInQueues::set_memory(std::span<const GuestRegion> regions) {
    std::vector<reference::Region> view;
    for (const GuestRegion& region : regions) {
        view.push_back({.address = region.address, .bytes = region.bytes});
    }
    memory_ = std::make_shared<const Memory>(
        Memory{.regions = {regions.begin(), regions.end()}, .view = reference::Memory{view}});
}

void StandInQueues::set_host_enable(std::uint32_t queue, bool enabled) {
    queues_.at(queue).enabled = enabled;
    level(queue, REG_Q_HOST, enabled ? 1 : 0);
    card_->change_queue(queue);
}

void StandInQueues::ring_doorbell(std::uint32_t queue) {
    if (flaw_ != Flaw::lost_doorbell) {
        look(queue);
    }
}

std::uint16_t StandInQueues::next_fetch(std::uint32_t queue) const {
    const Queue& at = queues_.at(queue);
    return at.state == spec::kDisabled ? at.setup.base : at.next;
}

void StandInQueues::finish_dma(std::uint64_t chain, DmaStep step) {
    const std::uint64_t now = card_->now_ns();
    const auto finish = [&](auto& operations) {
        for (Operation& operation : operations) {
            if (operation.chain == chain && operation.step == step) {
                operation.end_ns = now;
            }
        }
    };
    for (Queue& queue : queues_) {
        finish(queue.moves);
        finish(queue.returns);
        finish(queue.fenced);
    }
    while (complete_one()) {
    }
}

void StandInQueues::expire_coalescing(std::uint32_t queue) {
    Queue& at = queues_.at(queue);
    if (timer_due_ns(at)) {
        at.unreported.expire(card_->now_ns(), card_->coalescing(queue));
    }
}

void StandInQueues::change_settings() {
    for (std::uint32_t queue = 0; queue < queues_.size(); ++queue) {
        Queue& at = queues_[queue];
        if ((at.state == spec::kRun || at.state == spec::kError) && flaw_ != Flaw::stale_setting &&
            at.unreported.change(card_->now_ns(), card_->coalescing(queue))) {
            notify(queue);
        }
    }
}

void StandInQueues::hear_reset() {
    for (Queue& queue : queues_) {
        queue.held.reset();
        queue.must_look = false;
    }
}

// The registers

std::uint32_t StandInQueues::load(std::uint32_t queue, std::uint32_t offset) const {
    const Queue& at = queues_.at(queue);
    switch (offset) {
        case REG_Q_STATE:
            return at.state;
        case REG_Q_HOST:
            return at.enabled ? 1 : 0;
        case REG_Q_INFLIGHT:
            return static_cast<std::uint32_t>(at.chains.size());
        case REG_Q_ERR:
            return at.error;
        case REG_Q_RATE:
            return at.rate;
        case REG_Q_BURST:
            return at.depth;
        case REG_Q_BYTES:
            return counters_.bytes(queue);
        case REG_Q_THROTTLED:
            return at.throttled || at.held ? 1 : 0;
        case REG_Q_AGE_US: {
            std::uint64_t begin_ns = card_->now_ns();
            for (const Operation& operation : at.moves) {
                begin_ns = std::min(begin_ns, operation.begin_ns);
            }
            for (const Operation& operation : at.returns) {
                begin_ns = std::min(begin_ns, operation.begin_ns);
            }
            return static_cast<std::uint32_t>((card_->now_ns() - begin_ns) / spec::kNsPerUs);
        }
        default:
            return 0;
    }
}

bool StandInQueues::store(std::uint32_t queue, std::uint32_t offset, std::uint32_t value) {
    Queue& at = queues_.at(queue);
    switch (offset) {
        case REG_Q_CMD:
            return command(queue, value);
        case REG_Q_RATE:
            at.rate = value;
            at.bucket.set_rate(card_->now_ns(), value);
            break;
        case REG_Q_BURST:
            at.depth = value;
            at.bucket.set_depth(card_->now_ns(), value);
            break;
        case REG_Q_THROTTLED:
            at.throttled = at.throttled && (value & 1U) == 0;
            break;
        default:
            break;
    }
    return true;
}

bool StandInQueues::all_disabled() const {
    return std::ranges::all_of(queues_,
                               [](const Queue& at) { return at.state == spec::kDisabled; });
}

bool StandInQueues::is_legal(std::uint32_t command, std::uint32_t state, bool enabled,
                             bool driver_ok) {
    switch (command) {
        case spec::kStartQueue:
            return state == spec::kDisabled && enabled && driver_ok;
        case spec::kStopQueue:
            return state == spec::kRun || state == spec::kError;
        case spec::kAbortQueue:
            return state == spec::kRun || state == spec::kStopping || state == spec::kError;
        case spec::kResumeQueue:
            return state == spec::kHalted && enabled && driver_ok;
        case spec::kReleaseQueue:
            return state == spec::kHalted;
        case spec::kForceQueue:
            return state == spec::kAborting;
        default:
            return false;
    }
}

bool StandInQueues::command(std::uint32_t queue, std::uint32_t value) {
    Queue& at = queues_.at(queue);
    if (!is_legal(value, at.state, at.enabled, card_->driver_ok())) {
        return false;
    }
    card_->change_queue(queue);
    switch (value) {
        case spec::kStopQueue:
            leave(queue, spec::kStopping);
            break;
        case spec::kAbortQueue:
            leave(queue, spec::kAborting);
            break;
        case spec::kReleaseQueue:
            at.state = spec::kDisabled;
            break;
        case spec::kForceQueue:
            force(queue);
            break;
        default:
            run(queue, value == spec::kResumeQueue);
            break;
    }
    return true;
}

void StandInQueues::run(std::uint32_t queue, bool resumes) {
    Queue& at = queues_.at(queue);
    at.state = spec::kRun;
    at.error = 0;
    at.rings = {.descriptors = at.setup.descriptors,
                .available = at.setup.available,
                .used = at.setup.used,
                .size = at.setup.size};
    if (!resumes) {
        at.next = at.setup.base;
        at.used = memory_->view.load16(at.setup.used + 2);
    }
    at.bucket.fill(card_->now_ns());
    at.throttled = false;
    at.unreported = {};
    look(queue);
}

/// STOP and ABORT.
void StandInQueues::leave(std::uint32_t queue, std::uint32_t state) {
    Queue& at = queues_.at(queue);
    at.state = state;
    at.held.reset();
    if (state == spec::kAborting) {
        discard_idle(queue);
        if (direction(queue) == Direction::control) {
            card_->empty_slot();
        }
    }
    halt_if_empty(queue);
}

/// It runs in RUN and ERROR only.
std::optional<std::uint64_t> StandInQueues::timer_due_ns(const Queue& at) const {
    if (flaw_ == Flaw::silent_timer) {
        return std::nullopt;
    }
    if (at.state == spec::kRun || at.state == spec::kError ||
        (at.state == spec::kStopping && flaw_ == Flaw::restless_timer)) {
        return at.unreported.due_ns(card_->coalescing(number(at)));
    }
    return std::nullopt;
}

void StandInQueues::force(std::uint32_t queue) {
    Queue& at = queues_.at(queue);
    at.state = spec::kHalted;
    while (!at.chains.empty()) {
        discard(queue, 0);
    }
    at.fenced.append_range(std::exchange(at.moves, {}));
    at.fenced.append_range(std::exchange(at.returns, {}));
    if (direction(queue) == Direction::control) {
        card_->empty_slot();
    }
    report_at_halted(queue);
}

void StandInQueues::halt_if_empty(std::uint32_t queue) {
    Queue& at = queues_.at(queue);
    if ((at.state != spec::kStopping && at.state != spec::kAborting) || !at.chains.empty()) {
        return;
    }
    report_at_halted(queue);
    at.state = spec::kHalted;
    level(queue, REG_Q_STATE, spec::kHalted);
    card_->change_queue(queue);
}

bool StandInQueues::notify_in_time() {
    for (Queue& at : queues_) {
        if (const auto due = timer_due_ns(at); due && *due <= card_->now_ns()) {
            (void)at.unreported.report();
            notify(number(at));
            return true;
        }
    }
    return false;
}

/// COA-05
void StandInQueues::report_at_halted(std::uint32_t queue) {
    if (queues_.at(queue).unreported.report() != 0 && !card_->reset_requested() &&
        flaw_ != Flaw::silent_halt) {
        notify(queue);
    }
}

void StandInQueues::notify(std::uint32_t queue) {
    const std::uint32_t flags = memory_->view.load16(queues_.at(queue).rings.available);
    record(Observed::available_flags, queue, flags);
    if ((flags & 1U) == 0 || flaw_ == Flaw::loud) {
        record(Observed::notify, queue, 0);
    }
}

// The ring

reference::Look StandInQueues::look_at(std::uint32_t queue) {
    const Queue& at = queues_.at(queue);
    const std::uint16_t available = memory_->view.load16(at.rings.available + 2);
    record(Observed::available_index, queue, available);
    if (flaw_ == Flaw::unwrapped_index && available < at.next) {
        return {};
    }
    reference::Look found = reference::look_at(memory_->view, at.rings, direction(queue), at.next);
    if (flaw_ == Flaw::accepted_indirect && found.cause == Cause::indirect &&
        direction(queue) != Direction::control) {
        return {.cause = Cause::none,
                .chain = reference::Chain{
                    .head = memory_->view.load16(at.rings.available + 4 +
                                                 (std::uint64_t{2} * at.rings.slot(at.next))),
                    .readable = {{.address = at.rings.descriptors, .length = 100}},
                    .writable = {{.address = at.rings.descriptors, .length = 1}}}};
    }
    return found;
}

/// DEV-11. An RX queue looks only when a frame selects it.
void StandInQueues::look(std::uint32_t queue) {
    Queue& at = queues_.at(queue);
    at.must_look = false;
    if (direction(queue) == Direction::receive) {
        return;
    }
    while (runs(at) && at.chains.size() < places(queue)) {
        if (!at.held) {
            reference::Look found = look_at(queue);
            if (found.cause != Cause::none) {
                fail(queue, found.cause);
                return;
            }
            if (!found.chain) {
                return;
            }
            at.held = std::move(found.chain);
        }
        const std::uint64_t now = card_->now_ns();
        if (direction(queue) == Direction::transmit &&
            reference::end_of_transmit(*at.held, true) == End::sent) {
            const std::uint64_t bytes = reference::transmit_length(*at.held);
            if (!at.bucket.passes(now, bytes)) {
                at.throttled = true;
                return;
            }
            at.bucket.take(now, bytes);
        }
        const auto chain = std::exchange(at.held, std::nullopt);
        fetch(queue, chain.value_or(reference::Chain{}), std::nullopt, {});
    }
}

void StandInQueues::fail(std::uint32_t queue, Cause cause) {
    Queue& at = queues_.at(queue);
    at.state = spec::kError;
    at.error = std::to_underlying(cause);
    level(queue, REG_Q_ERR, at.error);
    level(queue, REG_Q_STATE, at.state);
    card_->change_queue(queue);
}

void StandInQueues::receive(std::uint32_t queue, std::uint32_t frame, const ByteString& bytes) {
    const auto drop = [&](Counter reason) {
        counters_.add(reason);
        card_->end_frame(frame, DROP_BASE + std::to_underlying(reason));
    };
    if (!runs(queues_.at(queue))) {
        drop(Counter::rx_queue);
        return;
    }
    const reference::Look found = look_at(queue);
    if (found.cause != Cause::none) {
        fail(queue, found.cause);
        drop(Counter::rx_ring_error);
    } else if (!found.chain) {
        drop(Counter::rx_no_buffer);
    } else {
        fetch(queue, *found.chain, frame, bytes);
    }
}

void StandInQueues::fetch(std::uint32_t queue, const reference::Chain& content,
                          std::optional<std::uint32_t> frame, const ByteString& bytes) {
    Queue& at = queues_.at(queue);
    Chain chain;
    chain.number = next_chain_++;
    chain.index = at.next++;
    chain.content = content;
    chain.memory = memory_;
    chain.frame = frame;
    chain.bytes = bytes;
    if (direction(queue) == Direction::receive) {
        chain.end = reference::end_of_receive(content, bytes.size());
    } else if (direction(queue) == Direction::transmit) {
        chain.end = reference::end_of_transmit(content, true);
        counters_.add(Counter::tx_fetched);
    }
    chain.worked = chain.end == End::buffer_size || chain.end == End::tx_length;
    record(Observed::fetch, queue, content.head, chain.number);
    const std::uint64_t number = chain.number;
    const bool moves = !chain.worked;
    at.chains.push_back(std::move(chain));
    if (moves) {
        at.moves.push_back(begin(queue, number, DmaStep::data));
    } else {
        // Behind a frame that has not left, this chain has to wait for its turn.
        choose_frames(queue);
    }
}

// DMA

StandInQueues::Operation StandInQueues::begin(std::uint32_t queue, std::uint64_t chain,
                                              DmaStep step) {
    const std::uint64_t now = card_->now_ns();
    std::uint64_t latency =
        timing_ == nullptr ? DmaTiming::DEFAULT_NS : timing_->latency_ns(queue, chain, step);
    if (flaw_ == Flaw::fixed_latency) {
        latency = DmaTiming::DEFAULT_NS;
    }
    record(Observed::dma_begin, queue, std::to_underlying(step), chain);
    return {.chain = chain,
            .step = step,
            .begin_ns = now,
            .end_ns = latency == DmaTiming::STUCK ? latency : now + latency};
}

/// DEV-10
void StandInQueues::start_returns(std::uint32_t queue) {
    Queue& at = queues_.at(queue);
    if (at.state == spec::kAborting) {
        return;
    }
    for (Chain& chain : at.chains) {
        if (!chain.worked) {
            return;
        }
        if (!std::exchange(chain.returns, true)) {
            at.returns.push_back(begin(queue, chain.number, DmaStep::element));
            at.returns.push_back(begin(queue, chain.number, DmaStep::index));
        }
    }
}

/// The frames whose turn it is. A frame that cannot leave has no turn on the wire.
void StandInQueues::choose_frames(std::uint32_t queue) {
    Queue& at = queues_.at(queue);
    if (at.state == spec::kAborting) {
        return;
    }
    for (Chain& chain : at.chains) {
        if (direction(queue) != Direction::transmit || chain.worked) {
            continue;
        }
        if (chain.ready || !chain.read) {
            break;
        }
        chain.end = reference::end_of_transmit(chain.content, card_->link_up());
        chain.ready = chain.end == End::sent;
        chain.worked = !chain.ready;
        wire_must_look_ |= chain.ready;
        if (chain.ready) {
            break;
        }
    }
    start_returns(queue);
}

void StandInQueues::end_move(std::uint32_t queue, const Operation& operation) {
    Queue& at = queues_.at(queue);
    const auto chain = std::ranges::find(at.chains, operation.chain, &Chain::number);
    const Direction way = direction(queue);
    if (operation.step == DmaStep::status) {
        const std::array<std::uint8_t, 1> status = {chain->status};
        const auto place = std::ranges::find_if(
            chain->content.writable, [](const auto& buffer) { return buffer.length != 0; });
        write_guest(*chain->memory, queue, place->address, status);
        chain->worked = true;
    } else if (way == Direction::receive) {
        ByteString bytes = reference::received_bytes(chain->bytes);
        std::span<const std::uint8_t> left{bytes};
        for (const reference::Buffer& buffer : chain->content.writable) {
            const std::size_t part = std::min<std::size_t>(left.size(), buffer.length);
            write_guest(*chain->memory, queue, buffer.address, left.first(part));
            left = left.subspan(part);
        }
        chain->worked = true;
    } else {
        const std::uint64_t skipped = way == Direction::transmit ? reference::kHeaderBytes : 0;
        chain->bytes = reference::gather(chain->memory->view, chain->content, skipped,
                                         chain->content.readable_bytes() - skipped);
        chain->read = true;
    }
    record(Observed::dma_end, queue, std::to_underlying(operation.step), operation.chain);
    if (at.state == spec::kAborting) {
        discard_idle(queue);
        halt_if_empty(queue);
    } else if (way == Direction::control && operation.step == DmaStep::data) {
        card_->fill_slot(chain->bytes);
    } else {
        choose_frames(queue);
    }
}

void StandInQueues::end_return(std::uint32_t queue) {
    Queue& at = queues_.at(queue);
    const Operation operation = at.returns.front();
    at.returns.pop_front();
    const std::uint32_t step = std::to_underlying(operation.step);
    if (at.state == spec::kAborting) {
        record(Observed::dma_end, queue, step | NO_EFFECT, operation.chain);
        discard_idle(queue);
        halt_if_empty(queue);
        return;
    }
    const Chain& chain = at.chains.front();
    if (operation.step == DmaStep::element) {
        std::uint32_t length = reference::used_length(chain.end, chain.bytes.size());
        length -= flaw_ == Flaw::short_length && chain.end == End::delivered
                      ? reference::kHeaderBytes
                      : 0;
        write_guest(*chain.memory, queue, at.rings.used_element(at.used),
                    little_endian<8>(chain.content.head | (std::uint64_t{length} << 32U)));
        record(Observed::used_element, queue, at.rings.slot(at.used), operation.chain);
        record(Observed::dma_end, queue, step, operation.chain);
        return;
    }
    ++at.used;
    write_guest(*chain.memory, queue, at.rings.used + 2, little_endian<2>(at.used));
    record(Observed::used_index, queue, at.used, operation.chain);
    record(Observed::dma_end, queue, step, operation.chain);
    end_chain(queue);
}

/// The used index of the first chain is visible.
void StandInQueues::end_chain(std::uint32_t queue) {
    Queue& at = queues_.at(queue);
    const Chain chain = std::move(at.chains.front());
    at.chains.pop_front();
    counters_.end(queue, chain.end, chain.bytes.size());
    if (chain.frame) {
        card_->end_frame(*chain.frame,
                         chain.end == End::delivered
                             ? queue
                             : DROP_BASE + std::to_underlying(Counter::rx_buffer_size));
    }
    if (at.state == spec::kStopping) {
        at.unreported.use_quietly(card_->now_ns());
        halt_if_empty(queue);
        return;
    }
    // Between a reset and ABORT the queue still reports.
    reference::Coalescing setting = card_->coalescing(queue);
    setting.packets += flaw_ == Flaw::late_count && setting.packets != 0 ? 1 : 0;
    if (at.unreported.use(card_->now_ns(), setting)) {
        notify(queue);
    }
    at.must_look = runs(at);
}

void StandInQueues::discard(std::uint32_t queue, std::size_t place) {
    Queue& at = queues_.at(queue);
    const Chain chain = std::move(at.chains[place]);
    at.chains.erase(at.chains.begin() + static_cast<std::ptrdiff_t>(place));
    record(Observed::discard, queue, 0, chain.number);
    // QUE-07, modulo 2^16.
    if (static_cast<std::uint16_t>(chain.index - at.next) >= 0x8000U &&
        flaw_ != Flaw::lost_chains) {
        at.next = chain.index;
    }
    if (chain.frame) {
        counters_.add(Counter::rx_discard);
        card_->end_frame(*chain.frame, DROP_BASE + std::to_underlying(Counter::rx_discard));
    } else if (direction(queue) == Direction::transmit) {
        counters_.add(Counter::tx_discard);
    }
}

/// QUE-09
void StandInQueues::discard_idle(std::uint32_t queue) {
    Queue& at = queues_.at(queue);
    for (std::size_t place = 0; place < at.chains.size();) {
        const std::uint64_t number = at.chains[place].number;
        if (std::ranges::contains(at.moves, number, &Operation::chain) ||
            std::ranges::contains(at.returns, number, &Operation::chain) ||
            (sending_ && sending_->chain == number)) {
            ++place;
        } else {
            discard(queue, place);
        }
    }
}

void StandInQueues::complete_command(std::uint32_t status) {
    Queue& at = queues_.back();
    if (!at.chains.empty()) {
        at.chains.front().status = static_cast<std::uint8_t>(status);
        at.moves.push_back(begin(number(at), at.chains.front().number, DmaStep::status));
    }
}

// The wire

void StandInQueues::load_wire() {
    wire_must_look_ = false;
    std::uint32_t ready = 0;
    for (const Queue& at : queues_) {
        ready |= std::ranges::any_of(at.chains, &Chain::ready) ? 1U << number(at) : 0U;
    }
    if (sending_ || ready == 0) {
        return;
    }
    const std::uint32_t queue = reference::next_on_the_wire(ready, last_served_);
    const Chain& chain = *std::ranges::find_if(queues_.at(queue).chains, &Chain::ready);
    sending_ = {
        .queue = queue,
        .chain = chain.number,
        .end_ns = card_->now_ns() + reference::wire_ns(chain.bytes.size(), card_->link_rate()),
        .bytes = chain.bytes};
}

void StandInQueues::leave_wire() {
    const Sending sent = std::exchange(sending_, std::nullopt).value_or(Sending{});
    last_served_ = sent.queue;
    wire_must_look_ = true;
    record(Observed::frame_sent, sent.queue, static_cast<std::uint32_t>(sent.bytes.size()),
           sent.chain);
    if (wire_ != nullptr) {
        wire_->sent(card_->now_ns(), std::as_bytes(std::span{sent.bytes}));
    }
    Queue& at = queues_.at(sent.queue);
    const auto chain = std::ranges::find(at.chains, sent.chain, &Chain::number);
    if (chain == at.chains.end()) {
        return;
    }
    chain->ready = false;
    chain->worked = true;
    if (at.state == spec::kAborting) {
        discard_idle(sent.queue);
        halt_if_empty(sent.queue);
    } else {
        choose_frames(sent.queue);
    }
}

// Time

/// When there are enough tokens for the chain that waits for them.
std::optional<std::uint64_t> StandInQueues::passes_at(const Queue& at, std::uint64_t now) {
    if (!at.held) {
        return std::nullopt;
    }
    return at.bucket.passes_at(now, reference::transmit_length(*at.held));
}

std::optional<StandInQueues::Due> StandInQueues::next_due() const {
    const std::uint64_t now = card_->now_ns();
    std::optional<Due> next;
    const auto offer = [&](std::uint64_t time_ns, Group group) {
        if (time_ns != DmaTiming::STUCK) {
            const Due due{.time_ns = std::max(now, time_ns), .group = group};
            next = next ? std::min(*next, due) : due;
        }
    };
    for (const Queue& at : queues_) {
        for (const auto* operations : {&at.moves, &at.fenced}) {
            for (const Operation& operation : *operations) {
                offer(operation.end_ns, Group::completion);
            }
        }
        if (!at.returns.empty()) {
            offer(at.returns.front().end_ns, Group::completion);
        }
        if (at.must_look) {
            offer(now, Group::look);
        }
        if (const auto passes = passes_at(at, now); passes && runs(at)) {
            offer(*passes, Group::limiter);
        }
        if (const auto due = timer_due_ns(at)) {
            offer(*due, Group::coalescing);
        }
    }
    if (sending_) {
        offer(sending_->end_ns, Group::completion);
    }
    if (wire_must_look_) {
        offer(now, Group::look);
    }
    return next;
}

bool StandInQueues::complete_one() {
    const std::uint64_t now = card_->now_ns();
    const auto is_due = [&](const Operation& operation) { return operation.end_ns <= now; };
    if (sending_ && sending_->end_ns <= now) {
        leave_wire();
        return true;
    }
    for (Queue& at : queues_) {
        const std::uint32_t queue = number(at);
        if (const auto move = std::ranges::find_if(at.moves, is_due); move != at.moves.end()) {
            const Operation operation = *move;
            at.moves.erase(move);
            end_move(queue, operation);
            return true;
        }
        if (!at.returns.empty() && is_due(at.returns.front())) {
            end_return(queue);
            return true;
        }
        if (const auto late = std::ranges::find_if(at.fenced, is_due); late != at.fenced.end()) {
            const Operation operation = *late;
            at.fenced.erase(late);
            if (flaw_ == Flaw::late_write) {
                write_guest(*memory_, queue, at.rings.used + 2, little_endian<2>(at.used));
            }
            record(Observed::dma_end, queue, std::to_underlying(operation.step) | NO_EFFECT,
                   operation.chain);
            return true;
        }
    }
    return false;
}

void StandInQueues::apply(Group group) {
    if (group == Group::coalescing || (group == Group::completion && flaw_ == Flaw::hasty_timer)) {
        if (notify_in_time() || group == Group::coalescing) {
            return;
        }
    }
    if (group == Group::completion) {
        (void)complete_one();
        return;
    }
    if (group == Group::look && wire_must_look_) {
        load_wire();
        return;
    }
    const std::uint64_t now = card_->now_ns();
    for (Queue& at : queues_) {
        const bool passes = at.held && at.bucket.passes(now, reference::transmit_length(*at.held));
        if (group == Group::look ? at.must_look : passes) {
            look(number(at));
            return;
        }
    }
}

}  // namespace nic::random
