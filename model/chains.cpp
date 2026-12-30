// The life of a chain from its fetch to its end, steps 4 to 8 of docs/spec/device-interface.md.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "adapter/split_ring.hpp"
#include "adapter/virtio.hpp"
#include "interface/observation.hpp"
#include "interface/settings.h"
#include "interface/testbench.hpp"
#include "model/device_bits.hpp"
#include "model/hardware.hpp"
#include "model/virtqueue.hpp"

namespace nic {
namespace {

constexpr std::size_t kHeader = sizeof(virtio::NetHeader);
constexpr std::uint64_t kBitsInMillionths = 8'000'000;  // Of one byte.

/// The bytes in front of a received frame, by RNG-05.
std::vector<std::uint8_t> with_header(std::span<const std::uint8_t> frame) {
    const virtio::NetHeader header{.num_buffers = 1};
    std::vector<std::uint8_t> bytes(kHeader);
    std::memcpy(bytes.data(), &header, kHeader);
    bytes.insert(bytes.end(), frame.begin(), frame.end());
    return bytes;
}

/// The one operation that ends next in an order of DEV-10, for a chain that is returning.
DmaStep next_return(const FetchedChain& chain) {
    return chain.operation(DmaStep::element).unfinished ? DmaStep::element : DmaStep::index;
}

}  // namespace

// --- Fetch

/// Step 4. Nothing if the memory has changed since the chain was checked, and is gone.
FetchedChain* Hardware::fetch(std::uint32_t queue, const CheckedChain& chain) {
    VirtQueue& own = state_.queues.at(queue);
    const auto ring = find_ring(own.ring, state_.memory);
    auto memory = locate(chain, state_.memory);
    if (!ring || !memory) {
        fail_queue(queue, RingError::address);
        return nullptr;
    }
    ++own.next;
    FetchedChain& fetched = own.chains.emplace_back(FetchedChain{.number = state_.fetched++,
                                                                 .memory = std::move(*memory),
                                                                 .writable = chain.writable,
                                                                 .ring = *ring,
                                                                 .used_ring = own.ring.used,
                                                                 .operations = {},
                                                                 .bytes = {},
                                                                 .frame = std::nullopt,
                                                                 .outcome = std::nullopt});
    record(Observed::fetch, queue, chain.head, fetched.number);
    return &fetched;
}

/// Without a length the frame is too short or too long, and its bytes are not read.
void Hardware::fetch_frame(std::uint32_t queue, const CheckedChain& chain,
                           std::optional<std::uint32_t> frame_bytes) {
    FetchedChain* const fetched = fetch(queue, chain);
    if (fetched == nullptr) {
        return;
    }
    count(Counter::tx_fetched);
    if (!frame_bytes) {
        fetched->outcome = Counter::tx_length;
        finish_work(queue, *fetched);
        return;
    }
    fetched->frame_bytes = *frame_bytes;
    begin_operation(queue, *fetched, DmaStep::data);
}

void Hardware::fetch_command(const CheckedChain& chain) {
    if (FetchedChain* const fetched = fetch(control_queue(), chain)) {
        begin_operation(control_queue(), *fetched, DmaStep::data);
    }
}

/// The end of the classification: the frame gets a chain or is dropped.
void Hardware::deliver(const ClassifiedFrame& frame) {
    const std::uint32_t queue = 2 * frame.pair;
    // No rule forbids the device to store a pair that does not exist. No queue is there.
    if (frame.pair >= fixed_.sizes.pairs || !may_fetch(queue)) {
        drop(frame.frame, Counter::rx_queue);
        return;
    }
    const auto found = next_chain(queue);
    if (!found || !*found) {
        drop(frame.frame, found ? Counter::rx_no_buffer : Counter::rx_ring_error);
        return;
    }
    FetchedChain* const fetched = fetch(queue, **found);
    if (fetched == nullptr) {
        drop(frame.frame, Counter::rx_ring_error);
        return;
    }
    fetched->frame = frame.frame;
    fetched->frame_bytes = static_cast<std::uint32_t>(frame.bytes.size());
    if (writable_size(fetched->memory) < kHeader + frame.bytes.size()) {
        fetched->outcome = Counter::rx_buffer_size;
        finish_work(queue, *fetched);
        return;
    }
    fetched->outcome = Counter::rx_delivered;
    fetched->bytes = frame.bytes;
    begin_operation(queue, *fetched, DmaStep::data);
}

void Hardware::drop(const ReceivedFrame& frame, Counter reason) {
    count(reason);
    record(Observed::frame_end, static_cast<std::uint32_t>(frame.number),
           DROP_BASE + std::to_underlying(reason));
    release_generation(frame.bank);
}

// --- DMA operations

void Hardware::begin_operation(std::uint32_t queue, FetchedChain& chain, DmaStep step) {
    const std::uint64_t latency =
        timing_ == nullptr ? DmaTiming::DEFAULT_NS : timing_->latency_ns(queue, chain.number, step);
    chain.operation(step) = {
        .unfinished = true,
        .begin_ns = state_.now_ns,
        .end_ns = latency > NEVER - state_.now_ns ? NEVER : state_.now_ns + latency};
    record(Observed::dma_begin, queue, std::to_underlying(step), chain.number);
}

/// DEV-12: the whole effect happens here. The end of `index` removes the chain, except in
/// ABORTING, where no used element or index becomes visible.
void Hardware::end_operation(std::uint32_t queue, FetchedChain& chain, DmaStep step) {
    chain.operation(step) = {};
    const bool returns = step == DmaStep::element || step == DmaStep::index;
    if (returns && state_.queues.at(queue).state == QueueState::aborting) {
        record(Observed::dma_end, queue, std::to_underlying(step) | NO_EFFECT, chain.number);
        return;
    }
    record(Observed::dma_end, queue, std::to_underlying(step), chain.number);
    switch (step) {
        case DmaStep::data:
            finish_data(queue, chain);
            break;
        case DmaStep::status:
            write_buffers(queue, chain, std::array{chain.status});
            finish_work(queue, chain);
            break;
        case DmaStep::element: {
            const std::uint32_t slot = chain.ring.slot(chain.used_index);
            chain.ring.write_element(slot, {.head = chain.memory.head, .length = chain.written});
            record(Observed::guest_write, queue, sizeof(virtio::UsedElement),
                   chain.used_ring + RingParts::used_element_offset(slot));
            record(Observed::used_element, queue, slot, chain.number);
            break;
        }
        case DmaStep::index: {
            const auto index = static_cast<std::uint16_t>(chain.used_index + 1);
            chain.ring.set_used_index(index);
            record(Observed::guest_write, queue, sizeof(index),
                   chain.used_ring + RingParts::USED_INDEX_OFFSET);
            record(Observed::used_index, queue, index, chain.number);
            end_first_chain(queue);
            break;
        }
    }
}

void Hardware::finish_data(std::uint32_t queue, FetchedChain& chain) {
    if (is_receive(queue)) {
        write_buffers(queue, chain, with_header(chain.bytes));
        finish_work(queue, chain);
        return;
    }
    if (state_.queues.at(queue).state == QueueState::aborting) {
        chain.work = Work::done;  // No frame and no command goes further.
        return;
    }
    chain.work = Work::read;
    if (queue == control_queue()) {
        chain.bytes = read_bytes(chain.memory, COMMAND_SIZE);
        pass_command();
        return;
    }
    chain.bytes = read_bytes(chain.memory, kHeader + chain.frame_bytes);
    chain.bytes.erase(chain.bytes.begin(), chain.bytes.begin() + kHeader);
    pass_frames(queue);
}

/// RNG-04. One entry for each range of guest addresses without a gap.
void Hardware::write_buffers(std::uint32_t queue, FetchedChain& chain,
                             std::span<const std::uint8_t> bytes) {
    write_bytes(chain.memory, bytes);
    chain.written = static_cast<std::uint32_t>(bytes.size());
    std::uint64_t left = bytes.size();
    Buffer range;
    for (const Buffer& buffer : chain.writable) {
        const auto length =
            static_cast<std::uint32_t>(std::min<std::uint64_t>(buffer.length, left));
        if (length == 0) {
            continue;
        }
        left -= length;
        if (range.length != 0 && range.address + range.length == buffer.address) {
            range.length += length;
            continue;
        }
        if (range.length != 0) {
            record(Observed::guest_write, queue, range.length, range.address);
        }
        range = {.address = buffer.address, .length = length};
    }
    record(Observed::guest_write, queue, range.length, range.address);
}

void Hardware::finish_dma(std::uint64_t chain, DmaStep step) {
    if (step > DmaStep::index) {
        fault();
        return;
    }
    if (finish_fenced(chain, step)) {
        return;
    }
    for (std::uint32_t queue = 0; queue < fixed_.queue_count; ++queue) {
        auto& chains = state_.queues.at(queue).chains;
        const auto found = std::ranges::find(chains, chain, &FetchedChain::number);
        if (found == chains.end() || !found->operation(step).unfinished) {
            continue;
        }
        // By DEV-10 a used element or index can still have to wait for an earlier one.
        std::uint64_t& end_ns = found->operation(step).end_ns;
        end_ns = std::min(end_ns, state_.now_ns);
        const bool in_turn = step == DmaStep::data || step == DmaStep::status ||
                             (found == chains.begin() && step == next_return(*found));
        if (in_turn) {
            end_operation(queue, *found, step);
            discard_idle_chains(queue);
        }
        return;
    }
    fault();
}

// --- Step 6 of a frame

/// Marks the first frame of the queue that has not left as ready, or drops it because the
/// link is down (BEH-04). Then the next one is the first.
void Hardware::pass_frames(std::uint32_t queue) {
    for (FetchedChain& chain : state_.queues.at(queue).chains) {
        if (chain.work == Work::done) {
            continue;
        }
        if (chain.work != Work::read) {
            return;
        }
        if (state_.link_state != 0) {
            chain.work = Work::ready;
            return;
        }
        chain.outcome = Counter::tx_link;
        finish_work(queue, chain);
    }
}

/// The first frame of the queue that is in this state. There is at most one.
const FetchedChain* Hardware::find_frame(std::uint32_t queue, Work work) const {
    const auto& chains = state_.queues.at(queue).chains;
    const auto found = std::ranges::find(chains, work, &FetchedChain::work);
    return found == chains.end() ? nullptr : &*found;
}

/// DEV-09: the TX queue whose ready frame the free wire takes.
std::optional<std::uint32_t> Hardware::next_sender() const {
    if (state_.sending) {
        return std::nullopt;
    }
    const std::uint32_t pairs = fixed_.sizes.pairs;
    for (std::uint32_t step = 0; step < pairs; ++step) {
        const std::uint32_t queue = (2 * ((state_.next_sending_pair + step) % pairs)) + 1;
        if (find_frame(queue, Work::ready) != nullptr) {
            return queue;
        }
    }
    return std::nullopt;
}

void Hardware::send_next_frame() {
    const std::optional<std::uint32_t> queue = next_sender();
    if (!queue) {
        return;
    }
    auto& chains = state_.queues.at(*queue).chains;
    FetchedChain& chain = *std::ranges::find(chains, Work::ready, &FetchedChain::work);
    chain.work = Work::executing;
    state_.next_sending_pair = (*queue / 2) + 1;
    const std::uint64_t bits = kBitsInMillionths * chain.frame_bytes;
    const std::uint64_t rate = state_.link_rate;
    // At a rate of 0, which the specification does not support, no frame ever leaves.
    state_.sending = {.queue = *queue,
                      .chain = chain.number,
                      .frame = std::move(chain.bytes),
                      .end_ns = rate == 0 ? NEVER : state_.now_ns + ((bits + rate - 1) / rate)};
}

void Hardware::end_transmission() {
    if (!state_.sending || state_.sending->end_ns > state_.now_ns) {
        return;
    }
    const Transmission sent = std::move(*state_.sending);
    state_.sending.reset();
    record(Observed::frame_sent, sent.queue, static_cast<std::uint32_t>(sent.frame.size()),
           sent.chain);
    if (wire_ != nullptr) {
        wire_->sent(state_.now_ns, std::as_bytes(std::span{sent.frame}));
    }
    auto& chains = state_.queues.at(sent.queue).chains;
    const auto chain = std::ranges::find(chains, sent.chain, &FetchedChain::number);
    if (chain == chains.end()) {
        return;  // FORCE has not waited for the frame.
    }
    chain->outcome = Counter::tx_sent;
    finish_work(sent.queue, *chain);
    pass_frames(sent.queue);
    discard_idle_chains(sent.queue);
}

// --- Step 6 of a command

/// Fills the slot with the command that has been read, unless an injected one is there.
void Hardware::pass_command() {
    auto& chains = state_.queues.at(control_queue()).chains;
    if (chains.empty() || chains.front().work != Work::read || slot_full()) {
        return;
    }
    FetchedChain& chain = chains.front();
    chain.work = Work::executing;
    fill_slot(chain.bytes, readable_size(chain.memory) > COMMAND_SIZE);
}

/// CC_DONE for the command in the slot.
void Hardware::finish_control_chain(std::uint8_t status) {
    auto& chains = state_.queues.at(control_queue()).chains;
    if (!chains.empty() && chains.front().work == Work::executing) {
        FetchedChain& chain = chains.front();
        chain.work = Work::moving;
        chain.status = status;
        begin_operation(control_queue(), chain, DmaStep::status);
        return;
    }
    pass_command();
}

/// ABORT and FORCE of the control queue empty the slot (QUE-07).
void Hardware::give_up_command() {
    if (!slot_full()) {
        return;
    }
    empty_slot();
    auto& chains = state_.queues.at(control_queue()).chains;
    if (!chains.empty() && chains.front().work == Work::executing) {
        chains.front().work = Work::done;
    }
}

// --- Return

/// Steps 5 and 6 are over.
void Hardware::finish_work(std::uint32_t queue, FetchedChain& chain) {
    chain.work = Work::done;
    VirtQueue& own = state_.queues.at(queue);
    if (own.state == QueueState::aborting) {
        return;  // No operation starts there.
    }
    // DEV-10: a chain waits until the one before it has started its return.
    for (FetchedChain& next : own.chains) {
        if (next.returning) {
            continue;
        }
        if (next.work != Work::done) {
            return;
        }
        next.returning = true;
        next.used_index = own.used++;
        begin_operation(queue, next, DmaStep::element);
        begin_operation(queue, next, DmaStep::index);
    }
}

/// Step 8 of the oldest chain.
void Hardware::end_first_chain(std::uint32_t queue) {
    VirtQueue& own = state_.queues.at(queue);
    const FetchedChain chain = std::move(own.chains.front());
    own.chains.pop_front();
    own.look_again = !is_receive(queue);

    if (own.state == QueueState::stopping) {
        ++own.unreported;
    } else {
        notify(queue, chain.ring);
    }
    count_chain(queue, chain);
    if (own.state == QueueState::stopping && own.chains.empty()) {
        report_used_chains(queue, chain.ring);
        finish_stop(queue);
    }
}

/// What rises at the end of a chain that is returned, by BEH-06.
void Hardware::count_chain(std::uint32_t queue, const FetchedChain& chain) {
    if (!chain.outcome) {
        return;
    }
    count(*chain.outcome);
    const bool of_legal_size =
        chain.outcome != Counter::tx_length && chain.outcome != Counter::rx_buffer_size;
    if (of_legal_size) {
        state_.queues.at(queue).bytes += chain.frame_bytes;
    }
    if (chain.frame) {
        const bool delivered = chain.outcome == Counter::rx_delivered;
        record(Observed::frame_end, static_cast<std::uint32_t>(chain.frame->number),
               delivered ? queue : DROP_BASE + std::to_underlying(*chain.outcome));
        release_generation(chain.frame->bank);
    }
}

/// RNG-03, for a notification that is due.
void Hardware::notify(std::uint32_t queue, const RingParts& ring) {
    const std::uint16_t flags = ring.available_flags();
    record(Observed::available_flags, queue, flags);
    if ((flags & virtio::kNoInterrupt) == 0) {
        record(Observed::notify, queue);
    }
}

/// COA-05: one notification for all chains that were used while the queue stopped. `ring` is
/// that of the last chain, because the present memory table may not have it (VHU-10).
void Hardware::report_used_chains(std::uint32_t queue, const RingParts& ring) {
    const bool unreported = std::exchange(state_.queues.at(queue).unreported, 0U) != 0;
    if (unreported && (state_.host_state & RESET_REQ) == 0) {
        notify(queue, ring);
    }
}

// --- Time

/// The end of the next completion, which can be in the past if it was in its turn only now.
std::uint64_t Hardware::next_completion_ns() const {
    std::uint64_t due = state_.sending ? state_.sending->end_ns : NEVER;
    for (const FencedOperation& operation : state_.fenced) {
        due = std::min(due, operation.end_ns);
    }
    if (!state_.classifications.empty()) {
        due = std::min(due, state_.classifications.begin()->first.time_ns);
    }
    for (const VirtQueue& queue : state_.queues) {
        for (const FetchedChain& chain : queue.chains) {
            for (const DmaStep step : {DmaStep::data, DmaStep::status}) {
                due = std::min(due, chain.operation(step).end_ns);
            }
        }
        if (!queue.chains.empty() && queue.chains.front().returning) {
            const FetchedChain& first = queue.chains.front();
            due = std::min(due, first.operation(next_return(first)).end_ns);
        }
    }
    return due;
}

void Hardware::end_operations(std::uint32_t queue) {
    auto& chains = state_.queues.at(queue).chains;
    const auto over = [this](const Operation& operation) {
        return operation.unfinished && operation.end_ns <= state_.now_ns;
    };
    for (FetchedChain& chain : chains) {
        for (const DmaStep step : {DmaStep::data, DmaStep::status}) {
            if (over(chain.operation(step))) {
                end_operation(queue, chain, step);
            }
        }
    }
    while (!chains.empty() && chains.front().returning) {
        const DmaStep step = next_return(chains.front());
        if (!over(chains.front().operation(step))) {
            break;
        }
        end_operation(queue, chains.front(), step);
    }
    discard_idle_chains(queue);
}

/// Whether the wire, a queue or a frame waits for the completions of this time.
bool Hardware::work_waiting() const {
    return !state_.classified.empty() || next_sender().has_value() ||
           std::ranges::any_of(state_.queues, &VirtQueue::look_again);
}

/// BEH-01: first every completion of this time, then the choice of the wire and the looks at
/// the rings. An operation without latency that starts there is a completion again.
void Hardware::complete() {
    for (bool again = true; again; again = next_completion_ns() <= state_.now_ns) {
        while (next_completion_ns() <= state_.now_ns) {
            end_classifications();
            for (std::uint32_t queue = 0; queue < fixed_.queue_count; ++queue) {
                end_operations(queue);
            }
            end_fenced_operations();
            end_transmission();
        }
        for (const ClassifiedFrame& frame : std::exchange(state_.classified, {})) {
            deliver(frame);
        }
        send_next_frame();
        for (std::uint32_t queue = 0; queue < fixed_.queue_count; ++queue) {
            if (std::exchange(state_.queues.at(queue).look_again, false)) {
                look(queue);
            }
        }
    }
}

}  // namespace nic
