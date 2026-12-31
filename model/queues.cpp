// The virtqueues of the device: what the host gives them, their registers and commands, and
// how a queue finds its next chain. The life of a fetched chain is in chains.cpp.

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "adapter/memory_table.hpp"
#include "adapter/split_ring.hpp"
#include "adapter/virtio.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"
#include "model/device_bits.hpp"
#include "model/hardware.hpp"
#include "model/virtqueue.hpp"

namespace nic {
namespace {

// Q_CMD.
constexpr std::uint32_t kStart = 1;
constexpr std::uint32_t kStop = 2;
constexpr std::uint32_t kAbort = 3;
constexpr std::uint32_t kResume = 4;
constexpr std::uint32_t kRelease = 5;
constexpr std::uint32_t kForce = 6;

// The races that explain a refused command.
constexpr std::uint32_t kResetFirst = 11;
constexpr std::uint32_t kStateFirst = 13;

constexpr std::uint64_t kNsPerUs = 1'000;
constexpr std::uint64_t kSmallestCommand = 2;  // Class and command.

/// The table of the queue commands.
bool is_legal(std::uint32_t command, std::uint32_t state, bool host_enabled, bool driver_ok) {
    const auto in = [state](QueueState wanted) { return state == std::to_underlying(wanted); };
    switch (command) {
        case kStart:
            return in(QueueState::disabled) && host_enabled && driver_ok;
        case kStop:
            return in(QueueState::run) || in(QueueState::error);
        case kAbort:
            return in(QueueState::run) || in(QueueState::stopping) || in(QueueState::error);
        case kResume:
            return in(QueueState::halted) && host_enabled && driver_ok;
        case kRelease:
            return in(QueueState::halted);
        case kForce:
            return in(QueueState::aborting);
        default:
            return false;
    }
}

}  // namespace

// --- Calls of the host

void Hardware::set_memory(std::span<const GuestRegion> regions) {
    std::vector<MappedRegion> mapped;
    for (const GuestRegion& region : regions) {
        if (region.bytes.size() > std::numeric_limits<std::uint64_t>::max() - region.address) {
            fault();
            return;
        }
        mapped.push_back(
            {.guest_address = region.address,
             .bytes = {// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): bytes too.
                       reinterpret_cast<std::uint8_t*>(region.bytes.data()), region.bytes.size()}});
    }
    state_.memory = MemoryTable{std::move(mapped)};
}

void Hardware::set_ring(std::uint32_t queue, const RingSetup& ring) {
    if (queue >= fixed_.queue_count || host_enabled(queue) || !std::has_single_bit(ring.size) ||
        ring.size > fixed_.ring_entries || !find_ring(ring, state_.memory)) {
        fault();
        return;
    }
    VirtQueue& own = state_.queues.at(queue);
    if (own.state != QueueState::disabled && own.state != QueueState::halted) {
        fault();
        return;
    }
    own.ring = ring;
}

void Hardware::ring_doorbell(std::uint32_t queue) {
    if (queue >= fixed_.queue_count) {
        fault();
        return;
    }
    if (!is_receive(queue)) {
        look(queue);
    }
}

/// VHU-04.
std::uint16_t Hardware::next_fetch(std::uint32_t queue) const {
    if (queue >= fixed_.queue_count) {
        fault();
        return 0;
    }
    const VirtQueue& own = state_.queues.at(queue);
    return own.state == QueueState::disabled ? own.ring.base : own.next;
}

/// 0 for an offset that cannot be read, because this call leaves no entry.
std::uint32_t Hardware::peek(std::uint32_t offset) const {
    return offset % sizeof(std::uint32_t) == 0 ? load_register(offset).value_or(0) : 0;
}

// --- Registers

std::optional<std::uint32_t> Hardware::load_queue_register(std::uint32_t queue,
                                                           std::uint32_t offset) const {
    const VirtQueue& own = state_.queues.at(queue);
    switch (offset) {
        case REG_Q_STATE:
            return std::to_underlying(own.state);
        case REG_Q_HOST:
            return host_enabled(queue) ? 1 : 0;
        case REG_Q_INFLIGHT:
            return static_cast<std::uint32_t>(own.chains.size());
        case REG_Q_ERR:
            return own.error;
        case REG_Q_RATE:
            return own.bucket.rate();
        case REG_Q_BURST:
            return own.bucket.depth();
        case REG_Q_BYTES:
            return own.bytes;
        case REG_Q_THROTTLED:
            return own.throttled ? 1 : 0;
        case REG_Q_AGE_US:
            return queue_age_us(own);
        default:
            return std::nullopt;
    }
}

bool Hardware::store_queue_register(std::uint32_t queue, std::uint32_t offset,
                                    std::uint32_t value) {
    VirtQueue& own = state_.queues.at(queue);
    switch (offset) {
        case REG_Q_CMD:
            command_queue(queue, value);
            return true;
        case REG_Q_RATE:
            own.bucket.set_rate(value, state_.now_ns);
            return true;
        case REG_Q_BURST:
            own.bucket.set_depth(value, state_.now_ns);
            return true;
        case REG_Q_THROTTLED:
            if ((value & 1U) != 0) {
                own.throttled = own.held.has_value();
            }
            return true;
        default:
            return false;
    }
}

std::uint32_t Hardware::queue_age_us(const VirtQueue& queue) const {
    std::uint64_t oldest = state_.now_ns;
    for (const FetchedChain& chain : queue.chains) {
        for (const Operation& operation : chain.operations) {
            oldest = std::min(oldest, operation.unfinished ? operation.begin_ns : state_.now_ns);
        }
    }
    return static_cast<std::uint32_t>((state_.now_ns - oldest) / kNsPerUs);
}

// --- Commands and states

void Hardware::command_queue(std::uint32_t queue, std::uint32_t command) {
    const VirtQueue& own = state_.queues.at(queue);
    if (!is_legal(command, std::to_underlying(own.state), host_enabled(queue),
                  (state_.host_state & DRIVER_OK) != 0)) {
        record_register(Observed::refused, queue_register(queue, REG_Q_CMD),
                        explain_refusal(own, command));
        change_misuse(state_.err_sticky | COMMAND_MISUSE);  // QUE-02
        return;
    }
    switch (command) {
        case kStart:
            start_queue(queue);
            break;
        case kStop:
            begin_stop(queue, QueueState::stopping);
            break;
        case kAbort:
            abort_queue(queue);
            break;
        case kResume:
            enter_run(queue);
            break;
        case kRelease:
            // The indices need no change, because START sets them.
            state_.queues.at(queue).state = QueueState::disabled;
            queue_level_changed(queue);
            break;
        default:
            force_queue(queue);
            break;
    }
}

/// The race that made a command illegal which was legal by what the firmware read last, or 0.
std::uint32_t Hardware::explain_refusal(const VirtQueue& queue, std::uint32_t command) const {
    const bool explained =
        queue.seen_state && is_legal(command, *queue.seen_state, queue.seen_host.value_or(0) != 0,
                                     (state_.seen_host_state.value_or(0) & DRIVER_OK) != 0);
    if (!explained) {
        return 0;
    }
    return state_.reset_since_seen ? kResetFirst : kStateFirst;
}

void Hardware::start_queue(std::uint32_t queue) {
    VirtQueue& own = state_.queues.at(queue);
    own.next = own.ring.base;
    const auto ring = present_ring(queue);
    own.used = ring ? ring->used_index() : 0;
    enter_run(queue);
}

/// START and RESUME.
void Hardware::enter_run(std::uint32_t queue) {
    VirtQueue& own = state_.queues.at(queue);
    own.state = QueueState::run;
    own.error = 0;
    own.bucket.fill(state_.now_ns);  // DEV-08
    own.throttled = false;
    queue_level_changed(queue);
    if (!is_receive(queue)) {
        look(queue);  // QUE-03
    }
}

/// To STOPPING or ABORTING. A chain that waits for tokens is forgotten and looked at again
/// after the next RESUME.
void Hardware::begin_stop(std::uint32_t queue, QueueState state) {
    VirtQueue& own = state_.queues.at(queue);
    own.state = state;
    own.held.reset();
    queue_level_changed(queue);
    if (own.chains.empty()) {
        report_before_halt(queue, present_ring(queue));
        finish_stop(queue);
    }
}

void Hardware::abort_queue(std::uint32_t queue) {
    if (queue == control_queue()) {
        give_up_command();
    }
    begin_stop(queue, QueueState::aborting);
    discard_idle_chains(queue);
}

/// Does not wait for anything. What is in progress goes on without its chain.
void Hardware::force_queue(std::uint32_t queue) {
    if (queue == control_queue()) {
        give_up_command();
    }
    discard_all_chains(queue);
    halt_queue(queue);
}

/// STOPPING and ABORTING end by themselves when nothing is in flight.
void Hardware::finish_stop(std::uint32_t queue) {
    record_register(Observed::level, queue_register(queue, REG_Q_STATE),
                    std::to_underlying(QueueState::halted));
    halt_queue(queue);
}

void Hardware::halt_queue(std::uint32_t queue) {
    VirtQueue& own = state_.queues.at(queue);
    own.state = QueueState::halted;
    // QUE-07. Chains are returned in order, so all behind the oldest discarded one are too.
    own.next = static_cast<std::uint16_t>(own.next - std::exchange(own.discarded, 0));
    queue_level_changed(queue);
}

void Hardware::fail_queue(std::uint32_t queue, RingError cause) {
    VirtQueue& own = state_.queues.at(queue);
    own.state = QueueState::error;
    own.error = std::to_underlying(cause);
    record_register(Observed::level, queue_register(queue, REG_Q_ERR), own.error);
    record_register(Observed::level, queue_register(queue, REG_Q_STATE),
                    std::to_underlying(own.state));
    queue_level_changed(queue);
}

// --- The next chain

bool Hardware::may_fetch(std::uint32_t queue) const {
    return state_.queues.at(queue).state == QueueState::run &&
           (state_.host_state & RESET_REQ) == 0;  // QUE-06
}

/// The ring of the queue in the present memory table, nothing if that does not have it.
std::optional<RingParts> Hardware::present_ring(std::uint32_t queue) const {
    return find_ring(state_.queues.at(queue).ring, state_.memory);
}

/// Steps 1 and 2: the chain at the next index, nothing if the ring is empty. An error has
/// moved the queue to ERROR.
std::expected<std::optional<CheckedChain>, RingError> Hardware::next_chain(std::uint32_t queue) {
    const VirtQueue& own = state_.queues.at(queue);
    const auto ring = present_ring(queue);
    if (!ring) {
        if (own.ring.size != 0) {
            fault();  // The host has taken the memory of a ring in use.
        }
        return std::nullopt;
    }
    const std::uint16_t available = ring->available_index();
    record(Observed::available_index, queue, available);
    auto found = ring->look(available, own.next, state_.memory);
    if (found && *found && !has_needed_bytes(queue, **found)) {
        found = std::unexpected(RingError::size);
    }
    if (!found) {
        fail_queue(queue, found.error());
    }
    return found;
}

/// RNG-16.
bool Hardware::has_needed_bytes(std::uint32_t queue, const CheckedChain& chain) const {
    const std::uint64_t readable = total_size(chain.readable);
    const bool writable = total_size(chain.writable) != 0;
    if (queue == control_queue()) {
        return readable >= kSmallestCommand && writable;
    }
    return is_receive(queue) ? writable : readable >= sizeof(virtio::NetHeader);
}

/// A TX or control queue looks at its ring and fetches as long as it can (DEV-11).
void Hardware::look(std::uint32_t queue) {
    const VirtQueue& own = state_.queues.at(queue);
    const std::size_t places = queue == control_queue() ? 1 : fixed_.transmit_places;
    while (may_fetch(queue) && !own.held && own.chains.size() < places) {
        auto found = next_chain(queue);
        if (!found || !*found) {
            return;
        }
        if (queue == control_queue()) {
            fetch_command(**found);
        } else {
            limit(queue, **found);
        }
    }
}

/// Step 3. A frame of an illegal length needs no tokens.
void Hardware::limit(std::uint32_t queue, CheckedChain& chain) {
    VirtQueue& own = state_.queues.at(queue);
    const std::uint64_t length = total_size(chain.readable) - sizeof(virtio::NetHeader);
    if (length < SMALLEST_FRAME || length > LARGEST_FRAME) {
        fetch_frame(queue, chain, std::nullopt);
        return;
    }
    const auto frame_bytes = static_cast<std::uint32_t>(length);
    if (own.bucket.take(frame_bytes, state_.now_ns)) {
        fetch_frame(queue, chain, frame_bytes);
        return;
    }
    own.held = {.chain = std::move(chain), .frame_bytes = frame_bytes};
    own.throttled = true;
}

/// The timers of the limiters.
void Hardware::release_held_chains() {
    for (std::uint32_t queue = 0; queue < fixed_.queue_count; ++queue) {
        VirtQueue& own = state_.queues.at(queue);
        if (!own.held || !may_fetch(queue) ||
            !own.bucket.take(own.held->frame_bytes, state_.now_ns)) {
            continue;
        }
        const HeldChain held = std::move(*own.held);
        own.held.reset();
        fetch_frame(queue, held.chain, held.frame_bytes);
        look(queue);
    }
}

std::uint64_t Hardware::next_release_ns() const {
    std::uint64_t due = NEVER;
    for (std::uint32_t queue = 0; queue < fixed_.queue_count; ++queue) {
        const VirtQueue& own = state_.queues.at(queue);
        if (own.held && may_fetch(queue)) {
            due = std::min(due, own.bucket.ready_ns(own.held->frame_bytes));
        }
    }
    return due;
}

}  // namespace nic
