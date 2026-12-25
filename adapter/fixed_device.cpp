#include "adapter/fixed_device.hpp"

#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <format>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "adapter/peer.hpp"
#include "adapter/virtio.hpp"

namespace nic {
namespace {

constexpr std::uint64_t bit(unsigned number) { return std::uint64_t{1} << number; }

// HIF-01: exactly these features.
constexpr std::uint64_t kFeatures = bit(virtio::kNetMac) | bit(virtio::kNetStatus) |
                                    bit(virtio::kNetCtrlVq) | bit(virtio::kNetCtrlRx) |
                                    bit(virtio::kNetCtrlVlan) | bit(virtio::kNetMq) |
                                    bit(virtio::kNetCtrlMacAddr) | bit(virtio::kVersion1) |
                                    bit(virtio::kNetNotfCoal) | bit(virtio::kNetRss);
// HIF-03: without these there is no service.
constexpr std::uint64_t kNeededFeatures =
    bit(virtio::kVersion1) | bit(virtio::kNetCtrlVq) | bit(virtio::kNetMq);

// Defined by the vhost-user protocol. The driver never sees this bit.
constexpr std::uint64_t kProtocolFeaturesBit = bit(30);
// VHU-01: MQ, REPLY_ACK, BACKEND_REQ and CONFIG.
constexpr std::uint64_t kProtocolFeatures = bit(0) | bit(3) | bit(5) | bit(9);

// The configuration space of the specification, link up, P = 4.
constexpr std::array<std::uint8_t, kConfigSize> kConfig{
    0x02, 0x4e, 0x49, 0x43, 0x00, 0x01,  // mac
    0x01, 0x00,                          // status
    0x04, 0x00,                          // max_virtqueue_pairs
    0x00, 0x00,                          // mtu
    0xff, 0xff, 0xff, 0xff, 0xff,        // speed, duplex
    40,                                  // rss_max_key_size
    0x80, 0x00,                          // rss_max_indirection_table_length
    0x3f, 0x00, 0x00, 0x00,              // supported_hash_types
};

constexpr std::size_t kNetHeader = sizeof(virtio::NetHeader);
constexpr std::size_t kMaxFrame = 1518;
constexpr std::size_t kMaxRecordedCommand = 4096;

std::string hex(std::span<const std::uint8_t> bytes) {
    std::string text;
    for (const std::uint8_t byte : bytes) {
        std::format_to(std::back_inserter(text), "{:02x}", byte);
    }
    return text;
}

/// Takes the file descriptors out of the ancillary data. False if some were lost.
bool take_files(msghdr& header, std::vector<UniqueFd>& files) {
    for (cmsghdr* part = CMSG_FIRSTHDR(&header); part != nullptr;
         part = CMSG_NXTHDR(&header, part)) {
        if (part->cmsg_level != SOL_SOCKET || part->cmsg_type != SCM_RIGHTS) {
            continue;
        }
        std::vector<int> descriptors((part->cmsg_len - CMSG_LEN(0)) / sizeof(int));
        std::memcpy(descriptors.data(), CMSG_DATA(part), descriptors.size() * sizeof(int));
        for (const int descriptor : descriptors) {
            files.emplace_back(descriptor);
        }
    }
    return (header.msg_flags & MSG_CTRUNC) == 0;
}

void set_nonblocking(int descriptor) {
    ::fcntl(descriptor, F_SETFL, ::fcntl(descriptor, F_GETFL) | O_NONBLOCK);
}

}  // namespace

FixedDevice::FixedDevice(UniqueFd socket, Recorder record)
    : socket_{std::move(socket)}, record_{std::move(record)} {
    // A front-end that stops in the middle of a message must not stop the device.
    set_nonblocking(socket_.get());
}

std::vector<int> FixedDevice::descriptors() const {
    std::vector<int> all{socket_.get()};
    for (const Queue& queue : queues_) {
        if (queue.host_enabled()) {
            all.push_back(queue.kick.get());
        }
    }
    return all;
}

bool FixedDevice::on_readable(int descriptor) {
    if (descriptor == socket_.get()) {
        const auto handled = receive().and_then(
            [this](bool complete) { return complete ? handle_message() : Handled{}; });
        if (!handled) {
            record_(std::format(R"({{"event":"disconnect","reason":"{}"}})", handled.error()));
        }
        return handled.has_value();
    }
    for (std::uint32_t index = 0; index < kQueueCount; ++index) {
        const Queue& queue = queues_.at(index);
        if (queue.kick.get() != descriptor || !queue.host_enabled()) {
            continue;
        }
        std::uint64_t kicks = 0;
        const ssize_t size = ::read(descriptor, &kicks, sizeof(kicks));
        const bool nothing = size < 0 && errno == EAGAIN;
        if (size != sizeof(kicks) && !nothing) {
            record_(R"({"event":"disconnect","reason":"kick descriptor is no event counter"})");
            return false;
        }
        serve(index);
    }
    return true;
}

std::expected<bool, ProtocolError> FixedDevice::receive() {
    const bool in_header = received_.size() < kHeaderSize;
    std::size_t wanted = kHeaderSize;
    if (!in_header) {
        const auto payload = payload_size(std::span{received_}.first<kHeaderSize>());
        if (!payload) {
            return std::unexpected(payload.error());
        }
        wanted += *payload;
    }
    // Never more than one message, so that descriptors stay with their message.
    std::array<std::uint8_t, kHeaderSize + kMaxPayload> bytes{};
    iovec place{.iov_base = bytes.data(), .iov_len = wanted - received_.size()};
    alignas(cmsghdr) std::array<std::byte, CMSG_SPACE(sizeof(int) * kMaxRegions)> ancillary{};
    msghdr header{};
    header.msg_iov = &place;
    header.msg_iovlen = 1;
    header.msg_control = ancillary.data();
    header.msg_controllen = ancillary.size();
    const ssize_t size = ::recvmsg(socket_.get(), &header, MSG_CMSG_CLOEXEC);
    if (size < 0) {
        return errno == EAGAIN ? std::expected<bool, ProtocolError>{false}
                               : std::unexpected("the connection failed");
    }
    if (!take_files(header, received_files_)) {
        return std::unexpected("too many file descriptors");
    }
    if (size == 0) {
        return std::unexpected(received_.empty() ? "closed" : "closed inside a message");
    }
    received_.append_range(std::span{bytes}.first(static_cast<std::size_t>(size)));
    if (received_.size() < kHeaderSize) {
        return false;
    }
    return payload_size(std::span{received_}.first<kHeaderSize>())
        .transform(
            [this](std::size_t payload) { return received_.size() == kHeaderSize + payload; });
}

FixedDevice::Handled FixedDevice::handle_message() {
    const auto bytes = std::exchange(received_, {});
    const auto message = parse_message(bytes, received_files_.size());
    if (!message) {
        return std::unexpected(message.error());
    }
    const Handled applied = apply(*message);
    received_files_.clear();
    return applied;
}

FixedDevice::Handled FixedDevice::apply(const Message& message) {
    Handled done;
    switch (message.request) {
        case Request::get_features:
            return send(make_reply(message.request, kFeatures | kProtocolFeaturesBit));
        case Request::get_protocol_features:
            return send(make_reply(message.request, kProtocolFeatures));
        case Request::get_queue_num:
            return send(make_reply(message.request, std::uint64_t{kQueueCount}));
        case Request::get_config:
            return reply_config(std::get<ConfigRange>(message.body));
        case Request::get_vring_base: {
            // VHU-04. Nothing is ever in flight here, so the ring stops at once.
            const std::uint32_t index = std::get<VringState>(message.body).queue;
            Queue& queue = queues_.at(index);
            queue.kick = UniqueFd{};
            return send(
                make_reply(message.request, VringState{.queue = index, .value = queue.next}));
        }
        case Request::set_owner:
        case Request::set_backend_req_fd:
            // Stage 0 never sends a request of its own, so the channel is closed.
            break;
        case Request::set_features:
            done = set_features(std::get<std::uint64_t>(message.body));
            break;
        case Request::set_protocol_features:
            if ((std::get<std::uint64_t>(message.body) & ~kProtocolFeatures) != 0) {
                return std::unexpected("protocol feature that was not offered");
            }
            break;
        case Request::set_mem_table: {
            auto mapped = GuestMemory::map(std::get<std::vector<MemoryRegion>>(message.body),
                                           received_files_);
            if (!mapped) {
                return std::unexpected(mapped.error());
            }
            memory_ = std::move(*mapped);
            break;
        }
        case Request::set_vring_addr: {
            const auto& address = std::get<VringAddress>(message.body);
            queues_.at(address.queue).addresses = {.descriptors = address.descriptors,
                                                   .available = address.available,
                                                   .used = address.used};
            break;
        }
        case Request::set_vring_num:
        case Request::set_vring_base:
        case Request::set_vring_enable:
            done = set_ring_state(message);
            break;
        case Request::set_vring_kick:
        case Request::set_vring_call:
        case Request::set_vring_err:
            done = set_ring_file(message);
            break;
    }
    if (done && message.needs_reply) {
        return send(make_reply(message.request, std::uint64_t{0}));
    }
    return done;
}

FixedDevice::Handled FixedDevice::set_features(std::uint64_t features) {
    if ((features & ~(kFeatures | kProtocolFeaturesBit)) != 0) {
        return std::unexpected("feature that was not offered");
    }
    if ((features & kProtocolFeaturesBit) == 0) {
        return std::unexpected("front-end without protocol features");
    }
    const std::uint64_t negotiated = features & ~kProtocolFeaturesBit;
    supported_ = (negotiated & kNeededFeatures) == kNeededFeatures;
    record_(std::format(R"({{"event":"features","value":{}}})", negotiated));
    return {};
}

FixedDevice::Handled FixedDevice::set_ring_state(const Message& message) {
    const auto state = std::get<VringState>(message.body);
    Queue& queue = queues_.at(state.queue);
    if (message.request == Request::set_vring_enable) {
        queue.enabled = state.value == 1;
        start_if_ready(state.queue);
        return {};
    }
    if (queue.host_enabled()) {
        return std::unexpected("size or index of a running ring changed");
    }
    // parse_message() has checked that the value fits.
    const auto value = static_cast<std::uint16_t>(state.value);
    if (message.request == Request::set_vring_num) {
        queue.size = value;
        return {};
    }
    queue.next = value;
    queue.failed = false;
    if (state.queue == kControlQueue) {
        // VHU-05: base 0 means that the driver starts again.
        driver_ready_ = driver_ready_ && value != 0;
        record_(std::format(R"({{"event":"control_queue_base","value":{}}})", value));
    }
    return {};
}

FixedDevice::Handled FixedDevice::set_ring_file(const Message& message) {
    const auto file = std::get<VringFile>(message.body);
    Queue& queue = queues_.at(file.queue);
    UniqueFd descriptor = file.has_descriptor ? std::move(received_files_.front()) : UniqueFd{};
    if (descriptor.valid()) {
        set_nonblocking(descriptor.get());
    }
    if (message.request == Request::set_vring_call) {
        queue.call = std::move(descriptor);
    } else if (message.request == Request::set_vring_kick) {
        if (!descriptor.valid()) {
            return std::unexpected("ring without a kick descriptor");
        }
        queue.kick = std::move(descriptor);
        start_if_ready(file.queue);
    }
    // The error descriptor is only for the front-end's log. It is not used.
    return {};
}

FixedDevice::Handled FixedDevice::reply_config(ConfigRange range) const {
    // The reply repeats offset, size and flags in front of the bytes.
    std::vector<std::uint8_t> payload(12);
    std::memcpy(payload.data(), &range, sizeof(range));
    const auto bytes = std::span{kConfig}.subspan(range.offset, range.size);
    payload.insert(payload.end(), bytes.begin(), bytes.end());
    return send(make_reply(Request::get_config, payload));
}

FixedDevice::Handled FixedDevice::send(std::span<const std::uint8_t> reply) const {
    const ssize_t size = ::send(socket_.get(), reply.data(), reply.size(), MSG_NOSIGNAL);
    if (size != std::ssize(reply)) {
        return std::unexpected("the front-end does not take a reply");
    }
    return {};
}

void FixedDevice::start_if_ready(std::uint32_t index) {
    if (!driver_ready_ && supported_ && std::ranges::all_of(queues_, &Queue::host_enabled)) {
        driver_ready_ = true;
        record_(R"({"event":"driver_ready"})");
        for (std::uint32_t other = 0; other < kQueueCount; ++other) {
            serve(other);
        }
        return;
    }
    // A resumed queue may hold chains whose kick came before the pause.
    serve(index);
}

void FixedDevice::serve(std::uint32_t index) {
    Queue& queue = queues_.at(index);
    const bool receive_queue = index < kControlQueue && index % 2 == 0;
    // A receive queue is read when a frame arrives.
    if (receive_queue || !driver_ready_ || !queue.host_enabled() || queue.failed) {
        return;
    }
    auto ring = SplitRing::open(memory_, queue.addresses, queue.size, queue.next);
    if (!ring) {
        fail(index, "ring outside guest memory");
        return;
    }
    const auto served =
        index == kControlQueue ? serve_control(*ring, queue) : serve_transmit(*ring, queue);
    queue.next = ring->next();
    if (!served) {
        fail(index, std::format("{}", std::to_underlying(served.error())));
    }
}

std::expected<void, RingError> FixedDevice::serve_transmit(SplitRing& ring, Queue& queue) {
    while (true) {
        const auto chain = ring.fetch();
        if (!chain) {
            return std::unexpected(chain.error());
        }
        if (!*chain) {
            return {};
        }
        if (readable_size(**chain) < kNetHeader) {
            return std::unexpected(RingError::size);
        }
        const auto bytes = read_bytes(**chain, kNetHeader + kMaxFrame + 1);
        complete(ring, queue, **chain, 0);
        if (bytes.size() > kNetHeader + kMaxFrame) {
            record_(R"({"event":"frame_too_long"})");
            continue;
        }
        const auto answer = answer_as_peer(std::span{bytes}.subspan(kNetHeader));
        if (!answer) {
            continue;
        }
        const bool delivered = deliver(answer->frame);
        if (answer->echo) {
            record_(std::format(
                R"({{"event":"echo_request","identifier":{},"sequence":{},"delivered":{}}})",
                answer->echo->identifier, answer->echo->sequence, delivered));
        }
    }
}

std::expected<void, RingError> FixedDevice::serve_control(SplitRing& ring, Queue& queue) {
    while (true) {
        const auto chain = ring.fetch();
        if (!chain) {
            return std::unexpected(chain.error());
        }
        if (!*chain) {
            return {};
        }
        if (readable_size(**chain) < virtio::kControlHeader || writable_size(**chain) < 1) {
            return std::unexpected(RingError::size);
        }
        const auto command = read_bytes(**chain, kMaxRecordedCommand);
        record_(
            std::format(R"({{"event":"control","class":{},"command":{},"length":{},"data":"{}"}})",
                        command[0], command[1], readable_size(**chain) - virtio::kControlHeader,
                        hex(std::span{command}.subspan(virtio::kControlHeader))));
        write_bytes(**chain, std::array<std::uint8_t, 1>{virtio::kControlOk});
        complete(ring, queue, **chain, 1);
    }
}

bool FixedDevice::deliver(std::span<const std::uint8_t> frame) {
    Queue& queue = queues_.front();
    if (!queue.host_enabled() || queue.failed) {
        return false;
    }
    auto ring = SplitRing::open(memory_, queue.addresses, queue.size, queue.next);
    if (!ring) {
        fail(0, "ring outside guest memory");
        return false;
    }
    const auto chain = ring->fetch();
    if (!chain) {
        fail(0, std::format("{}", std::to_underlying(chain.error())));
        return false;
    }
    if (!*chain) {
        return false;
    }
    if (writable_size(**chain) == 0) {
        fail(0, std::format("{}", std::to_underlying(RingError::size)));
        return false;
    }
    const std::size_t size = kNetHeader + frame.size();
    const bool fits = writable_size(**chain) >= size;
    if (fits) {
        // RNG-05: num_buffers is 1, everything else is 0.
        const virtio::NetHeader header{.num_buffers = 1};
        std::vector<std::uint8_t> bytes(kNetHeader);
        std::memcpy(bytes.data(), &header, kNetHeader);
        bytes.insert(bytes.end(), frame.begin(), frame.end());
        write_bytes(**chain, bytes);
    }
    complete(*ring, queue, **chain, fits ? static_cast<std::uint32_t>(size) : 0);
    queue.next = ring->next();
    return fits;
}

void FixedDevice::complete(SplitRing& ring, const Queue& queue, const Chain& chain,
                           std::uint32_t written) {
    if (ring.complete(chain, written) && queue.call.valid()) {
        // A full counter already means that a notification waits.
        const std::uint64_t one = 1;
        [[maybe_unused]] const ssize_t size = ::write(queue.call.get(), &one, sizeof(one));
    }
}

void FixedDevice::fail(std::uint32_t index, std::string_view cause) {
    queues_.at(index).failed = true;
    record_(std::format(R"({{"event":"ring_error","queue":{},"cause":"{}"}})", index, cause));
}

}  // namespace nic
