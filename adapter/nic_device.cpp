#include "adapter/nic_device.hpp"

#include <poll.h>
#include <sys/types.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <iostream>
#include <iterator>
#include <optional>
#include <span>
#include <utility>
#include <variant>
#include <vector>

#include "adapter/guest_memory.hpp"
#include "adapter/memory_table.hpp"
#include "adapter/peer.hpp"
#include "adapter/split_ring.hpp"
#include "adapter/unique_fd.hpp"
#include "adapter/vhost_message.hpp"
#include "adapter/vhost_socket.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"

namespace nic {
namespace {

// Defined by the vhost-user protocol. The driver never sees this bit.
constexpr std::uint64_t kProtocolFeaturesBit = std::uint64_t{1} << 30U;
// VHU-01: MQ, REPLY_ACK, BACKEND_REQ and CONFIG.
constexpr std::uint64_t kProtocolFeatures = (1U << 0U) | (1U << 3U) | (1U << 5U) | (1U << 9U);

// Q_STATE.
constexpr std::uint32_t kDisabled = 0;
constexpr std::uint32_t kRun = 1;
constexpr std::uint32_t kHalted = 4;

constexpr std::uint32_t queue_register(std::uint32_t queue, std::uint32_t offset) {
    return REG_QUEUE_BASE + (queue * REG_QUEUE_STRIDE) + offset;
}

PowerOn with_wire(Wire& wire) {
    PowerOn options;
    options.wire = &wire;
    return options;
}

}  // namespace

NicDevice::NicDevice(const MachineFactory& make, LineSink sink, std::uint64_t now_ns,
                     Capture* capture)
    : sink_{std::move(sink)},
      capture_{capture},
      machine_{make(with_wire(*this), *this)},
      clock_{*machine_, now_ns} {}

// --- What the process does

void NicDevice::connect(UniqueFd socket) {
    socket_.emplace(std::move(socket));
    record_.add("connected");
}

std::vector<pollfd> NicDevice::waits() const {
    std::vector<pollfd> all;
    for (const Queue& queue : queues_) {
        if (queue.on) {
            all.push_back({.fd = queue.kick.get(), .events = POLLIN, .revents = 0});
        }
    }
    // Before the firmware is ready nothing is read (VHU-02). While a queue stops, the next
    // message waits as well, but the end of the connection does not.
    if (socket_ && firmware_ready_) {
        const short events = stopping_ ? POLLRDHUP : POLLIN;
        all.push_back({.fd = socket_->get(), .events = events, .revents = 0});
    }
    return all;
}

void NicDevice::on_ready(int descriptor) {
    if (!socket_) {
        return;
    }
    if (descriptor == socket_->get()) {
        serve(stopping_ ? std::unexpected("closed") : on_socket());
        return;
    }
    for (std::uint32_t index = 0; index < kQueueCount; ++index) {
        if (queues_.at(index).on && queues_.at(index).kick.get() == descriptor) {
            serve(on_kick(index));
            return;
        }
    }
}

void NicDevice::advance(std::uint64_t now_ns) {
    if (const std::uint64_t cut = clock_.cut_lag(now_ns); cut != 0) {
        record_.add("clock_cut", std::format(R"("ns":{})", cut));
    }
    clock_.step(now_ns);
    send_answers();
    // VHU-10. The last table stays, because the next chain uses it.
    std::erase_if(memories_, [this](const Memory& memory) {
        return memory.chains == 0 && &memory != &memories_.back();
    });
    firmware_ready_ = firmware_ready_ || machine_->peek(REG_FW_STATE) != 0;
    if (socket_) {
        serve(reply_to_stop());
    }
    record_.flush(sink_);
}

void NicDevice::finish() {
    record_.add_queues();
    record_.flush(sink_);
}

/// The answers of the peer arrive now. They could not during the step that sent the question.
void NicDevice::send_answers() {
    for (PeerAnswer& answer : std::exchange(answers_, {})) {
        const auto frame =
            static_cast<std::uint32_t>(machine_->receive(answer.frame, machine_->now_ns(), 0));
        if (answer.echo) {
            record_.answer_sent(frame, *answer.echo);
        }
        if (capture_ != nullptr) {
            arriving_.emplace(frame, std::move(answer.frame));
        }
    }
}

// --- What the machine reports

void NicDevice::observe(const Observation& entry) noexcept {
    switch (entry.kind) {
        case Observed::fetch: {
            Memory& memory = memories_.back();
            ++memory.chains;
            chains_.emplace(entry.guest, &memory);
            record_.fetched(entry, last_fetched(entry.address));
            return;
        }
        case Observed::used_index:
        case Observed::discard:
            end_chain(entry.guest);
            break;
        case Observed::pending:
            // QUE-01: every change of a queue comes by here.
            if (entry.address - REGISTER_BASE == REG_QUEUE_PENDING) {
                note_run(static_cast<std::uint32_t>(std::countr_zero(entry.value)));
            }
            break;
        case Observed::classify_begin:
            capture_arrival(entry);
            break;
        case Observed::notify:
            signal(queues_.at(entry.address));
            break;
        case Observed::config_read:
            config_.at(entry.address / sizeof(std::uint32_t)) = entry.value;
            break;
        case Observed::fault:
            std::cerr << std::format("nic_device: fault of the device at {} ns, address {:#x}\n",
                                     entry.time_ns, entry.address);
            break;
        default:
            break;
    }
    record_.observe(entry);
}

/// Not when the frame is handed over: what the device sends at the same time comes first.
void NicDevice::capture_arrival(const Observation& entry) {
    if (const auto frame = arriving_.extract(entry.address)) {
        capture_->received(entry.time_ns, std::as_bytes(std::span{frame.mapped()}));
    }
}

void NicDevice::sent(std::uint64_t time_ns, std::span<const std::byte> frame) noexcept {
    if (capture_ != nullptr) {
        capture_->sent(time_ns, frame);
    }
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): bytes too.
    const std::span bytes{reinterpret_cast<const std::uint8_t*>(frame.data()), frame.size()};
    if (auto answer = answer_as_peer(bytes)) {
        answers_.push_back(std::move(*answer));
    }
}

/// The chain that the queue has just fetched, read a second time for the record only. Nothing
/// if a received frame has fetched it, or if the driver has changed the ring in between.
std::optional<Chain> NicDevice::last_fetched(std::uint32_t queue) const {
    if (queue != kControlQueue && queue % 2 == 0) {
        return std::nullopt;
    }
    const MemoryTable& memory = memories_.back().mapped.table();
    const auto ring = translated(queue).and_then(
        [&](const RingSetup& setup) { return find_ring(setup, memory); });
    if (!ring) {
        return std::nullopt;
    }
    const std::uint16_t next = machine_->next_fetch(queue);
    const auto found = ring->look(next, static_cast<std::uint16_t>(next - 1), memory);
    return found && *found ? locate(**found, memory) : std::nullopt;
}

/// The memory is unmapped later, because the device still reads the flags of the ring.
void NicDevice::end_chain(std::uint64_t chain) {
    const auto found = chains_.find(chain);
    if (found != chains_.end()) {
        --found->second->chains;
        chains_.erase(found);
    }
}

/// VHU-04: from here on the device counts, and no longer the front-end.
void NicDevice::note_run(std::uint32_t queue) {
    if (state(queue) == kRun) {
        queues_.at(queue).base_is_next = false;
    }
}

void NicDevice::signal(const Queue& queue) {
    if (queue.call.valid()) {
        // A full counter already means that a notification waits.
        const std::uint64_t one = 1;
        [[maybe_unused]] const ssize_t size = ::write(queue.call.get(), &one, sizeof(one));
    }
}

// --- The connection

void NicDevice::serve(const Handled& handled) {
    if (!handled) {
        disconnect(handled.error());
        return;
    }
    // VHU-06. The device clears DRIVER_OK by itself when a reset is requested.
    if (std::ranges::all_of(queues_, &Queue::on) && machine_->peek(REG_HOST_STATE) == 0) {
        machine_->set_driver_ok(features_);
        record_.add("driver_ready");
    }
}

/// VHU-08 as far as it is there: every queue is off, and the memory stays mapped.
void NicDevice::disconnect(ProtocolError reason) {
    for (std::uint32_t index = 0; index < kQueueCount; ++index) {
        if (queues_.at(index).on) {
            machine_->set_host_enable(index, false);
        }
        queues_.at(index) = {};
    }
    stopping_.reset();
    socket_.reset();
    record_.add("disconnect", std::format(R"("reason":"{}")", reason));
}

NicDevice::Handled NicDevice::on_kick(std::uint32_t index) {
    std::uint64_t kicks = 0;
    const ssize_t size = ::read(queues_.at(index).kick.get(), &kicks, sizeof(kicks));
    const bool nothing = size < 0 && errno == EAGAIN;
    if (size != sizeof(kicks) && !nothing) {
        return std::unexpected("kick descriptor is no event counter");
    }
    machine_->ring_doorbell(index);
    return {};
}

NicDevice::Handled NicDevice::on_socket() {
    if (!socket_) {
        return {};
    }
    auto incoming = socket_->receive();
    if (!incoming) {
        return std::unexpected(incoming.error());
    }
    return *incoming ? handle(**incoming) : Handled{};
}

NicDevice::Handled NicDevice::send(std::span<const std::uint8_t> reply) {
    return socket_ ? socket_->send(reply) : Handled{};
}

/// Requests with an answer of their own. Every other one gets an answer if it wants one.
NicDevice::Handled NicDevice::handle(VhostSocket::Incoming& incoming) {
    const Message& message = incoming.message;
    switch (message.request) {
        case Request::get_features:
            return send(make_reply(message.request, offered_features() | kProtocolFeaturesBit));
        case Request::get_protocol_features:
            return send(make_reply(message.request, kProtocolFeatures));
        case Request::get_queue_num:
            return send(make_reply(message.request, std::uint64_t{kQueueCount}));
        case Request::get_config:
            return reply_config(std::get<ConfigRange>(message.body));
        case Request::get_vring_base: {
            stopping_ = std::get<VringState>(message.body).queue;
            queues_.at(*stopping_).kick = UniqueFd{};
            return update(*stopping_).and_then([this] { return reply_to_stop(); });
        }
        default:
            break;
    }
    const Handled done = apply(incoming);
    if (done && message.needs_reply) {
        return send(make_reply(message.request, std::uint64_t{0}));
    }
    return done;
}

NicDevice::Handled NicDevice::apply(VhostSocket::Incoming& incoming) {
    const Message& message = incoming.message;
    switch (message.request) {
        case Request::set_features:
            return set_features(std::get<std::uint64_t>(message.body));
        case Request::set_protocol_features:
            if ((std::get<std::uint64_t>(message.body) & ~kProtocolFeatures) != 0) {
                return std::unexpected("protocol feature that was not offered");
            }
            return {};
        case Request::set_mem_table:
            return set_memory(std::get<std::vector<MemoryRegion>>(message.body), incoming.files);
        case Request::set_vring_num:
        case Request::set_vring_addr:
        case Request::set_vring_base:
            return set_ring_part(message);
        case Request::set_vring_enable: {
            const auto state = std::get<VringState>(message.body);
            queues_.at(state.queue).enabled = state.value == 1;
            return update(state.queue);
        }
        case Request::set_vring_kick:
        case Request::set_vring_call: {
            const auto file = std::get<VringFile>(message.body);
            return set_ring_file(
                message.request, file.queue,
                file.has_descriptor ? std::move(incoming.files.front()) : UniqueFd{});
        }
        default:
            // SET_OWNER says nothing. The error descriptor is only for the front-end's log. The
            // back-end channel is closed, because nothing is sent over it yet.
            return {};
    }
}

NicDevice::Handled NicDevice::set_features(std::uint64_t features) {
    if ((features & ~(offered_features() | kProtocolFeaturesBit)) != 0) {
        return std::unexpected("feature that was not offered");
    }
    if ((features & kProtocolFeaturesBit) == 0) {
        return std::unexpected("front-end without protocol features");
    }
    features_ = features & ~kProtocolFeaturesBit;
    record_.add("features", std::format(R"("value":{})", features_));
    return {};
}

NicDevice::Handled NicDevice::set_memory(std::span<const MemoryRegion> regions,
                                         std::span<const UniqueFd> files) {
    auto mapped = GuestMemory::map(regions, files);
    if (!mapped) {
        return std::unexpected(mapped.error());
    }
    memories_.push_back({.mapped = std::move(*mapped)});
    std::vector<GuestRegion> given;
    for (const MappedRegion& region : memories_.back().mapped.table().regions()) {
        given.push_back(
            {.address = region.guest_address, .bytes = std::as_writable_bytes(region.bytes)});
    }
    machine_->set_memory(given);
    return {};
}

NicDevice::Handled NicDevice::set_ring_part(const Message& message) {
    if (message.request == Request::set_vring_addr) {
        const auto& address = std::get<VringAddress>(message.body);
        const RingAddresses addresses{.descriptors = address.descriptors,
                                      .available = address.available,
                                      .used = address.used};
        Queue& queue = queues_.at(address.queue);
        // QEMU repeats the addresses of a running ring when it only changes the logging.
        if (queue.addresses == addresses) {
            return {};
        }
        queue.addresses = addresses;
        queue.ring_changed = true;
        return queue.on ? Handled{std::unexpected("address of a running ring changed")} : Handled{};
    }
    const auto state = std::get<VringState>(message.body);
    Queue& queue = queues_.at(state.queue);
    if (queue.on) {
        return std::unexpected("size or index of a running ring changed");
    }
    queue.ring_changed = true;
    // parse_message() has checked that the value fits.
    const auto value = static_cast<std::uint16_t>(state.value);
    if (message.request == Request::set_vring_num) {
        queue.size = value;
        return {};
    }
    queue.base = value;
    queue.base_is_next = true;
    if (state.queue == kControlQueue) {
        record_.add("control_queue_base", std::format(R"("value":{})", value));
        if (value == 0) {
            machine_->request_reset();  // VHU-05
        }
    }
    return {};
}

NicDevice::Handled NicDevice::set_ring_file(Request request, std::uint32_t index,
                                            UniqueFd descriptor) {
    Queue& queue = queues_.at(index);
    if (descriptor.valid()) {
        set_nonblocking(descriptor);
    }
    if (request == Request::set_vring_call) {
        queue.call = std::move(descriptor);
        if (queue.on) {
            signal(queue);  // VHU-09
        }
        return {};
    }
    if (!descriptor.valid()) {
        return std::unexpected("ring without a kick descriptor");
    }
    queue.kick = std::move(descriptor);
    return update(index);
}

NicDevice::Handled NicDevice::reply_config(ConfigRange range) {
    machine_->read_config();  // Fills `config_` through observe().
    std::array<std::uint8_t, kConfigSize> bytes{};
    std::memcpy(bytes.data(), config_.data(), kConfigSize);
    // The reply repeats offset, size and flags in front of the bytes.
    std::vector<std::uint8_t> payload(12);
    std::memcpy(payload.data(), &range, sizeof(range));
    payload.append_range(std::span{bytes}.subspan(range.offset, range.size));
    return send(make_reply(Request::get_config, payload));
}

/// VHU-03: switches the queue on or off in the machine, as its descriptor and its enable say.
NicDevice::Handled NicDevice::update(std::uint32_t index) {
    Queue& queue = queues_.at(index);
    const bool wanted = queue.enabled && queue.kick.valid();
    if (wanted == queue.on) {
        return {};
    }
    if (wanted && queue.ring_changed) {
        if (!is_stopped(index)) {
            return std::unexpected("ring changed before the queue had stopped");
        }
        const auto setup = translated(index);
        if (!setup || !find_ring(*setup, memories_.back().mapped.table())) {
            // As fixed_device does. The queue stays off.
            record_.add("ring_error",
                        std::format(R"("queue":{},"cause":"ring outside guest memory")", index));
            return {};
        }
        machine_->set_ring(index, *setup);
        queue.ring_changed = false;
    }
    queue.on = wanted;
    machine_->set_host_enable(index, wanted);
    return {};
}

/// The ring in guest addresses, nothing if a part of it is outside guest memory.
std::optional<RingSetup> NicDevice::translated(std::uint32_t index) const {
    if (memories_.empty()) {
        return std::nullopt;
    }
    const Queue& queue = queues_.at(index);
    const MemoryTable& memory = memories_.back().mapped.table();
    const auto descriptors = memory.guest_address_of(queue.addresses.descriptors);
    const auto available = memory.guest_address_of(queue.addresses.available);
    const auto used = memory.guest_address_of(queue.addresses.used);
    if (!descriptors || !available || !used) {
        return std::nullopt;
    }
    return RingSetup{.descriptors = *descriptors,
                     .available = *available,
                     .used = *used,
                     .size = queue.size,
                     .base = queue.base};
}

/// VHU-04: answers GET_VRING_BASE as soon as the queue has stopped.
NicDevice::Handled NicDevice::reply_to_stop() {
    if (!stopping_ || !is_stopped(*stopping_)) {
        return {};
    }
    const std::uint32_t queue = *stopping_;
    stopping_.reset();
    return send(make_reply(Request::get_vring_base, {.queue = queue, .value = next_index(queue)}));
}

std::uint64_t NicDevice::offered_features() const {
    return (std::uint64_t{machine_->peek(REG_FEAT_OFFER_HIGH)} << 32U) |
           machine_->peek(REG_FEAT_OFFER_LOW);
}

/// VHU-04
std::uint16_t NicDevice::next_index(std::uint32_t queue) const {
    const Queue& own = queues_.at(queue);
    return own.base_is_next ? own.base : machine_->next_fetch(queue);
}

std::uint32_t NicDevice::state(std::uint32_t queue) const {
    return machine_->peek(queue_register(queue, REG_Q_STATE));
}

bool NicDevice::is_stopped(std::uint32_t queue) const {
    return state(queue) == kDisabled || state(queue) == kHalted;
}

}  // namespace nic
