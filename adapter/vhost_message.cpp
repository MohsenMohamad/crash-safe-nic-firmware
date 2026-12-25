#include "adapter/vhost_message.hpp"

#include <algorithm>
#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <limits>
#include <span>
#include <utility>
#include <vector>

namespace nic {
namespace {

static_assert(std::endian::native == std::endian::little, "the protocol has host byte order");

constexpr std::uint32_t kVersion = 1;
constexpr std::uint32_t kReplyFlag = 1U << 2U;
constexpr std::uint32_t kNeedReplyFlag = 1U << 3U;
constexpr std::uint32_t kMaxRingSize = 32768;

using Bytes = std::span<const std::uint8_t>;

/// The caller has checked that the value lies inside.
template <std::unsigned_integral T>
T load(Bytes bytes, std::size_t offset) {
    T value{};
    const Bytes field = bytes.subspan(offset, sizeof(T));
    std::memcpy(&value, field.data(), field.size());
    return value;
}

template <std::unsigned_integral T>
void append(std::vector<std::uint8_t>& bytes, T value) {
    const auto raw = std::bit_cast<std::array<std::uint8_t, sizeof(T)>>(value);
    bytes.insert(bytes.end(), raw.begin(), raw.end());
}

bool overflows(std::uint64_t start, std::uint64_t size) {
    return size > std::numeric_limits<std::uint64_t>::max() - start;
}

/// What a request looks like, apart from the values in its payload.
struct Shape {
    std::size_t payload = 0;
    std::size_t descriptors = 0;
};

using Body = decltype(Message::body);
using Parsed = std::expected<Body, ProtocolError>;

std::expected<void, ProtocolError> expect_shape(Bytes payload, std::size_t descriptors,
                                                Shape shape) {
    if (payload.size() != shape.payload) {
        return std::unexpected("wrong payload size");
    }
    if (descriptors != shape.descriptors) {
        return std::unexpected("wrong number of file descriptors");
    }
    return {};
}

Parsed parse_number(Bytes payload, std::size_t descriptors) {
    return expect_shape(payload, descriptors, {.payload = 8}).transform([&] {
        return Body{load<std::uint64_t>(payload, 0)};
    });
}

Parsed parse_empty(Bytes payload, std::size_t descriptors, std::size_t expected_descriptors) {
    return expect_shape(payload, descriptors, {.descriptors = expected_descriptors}).transform([] {
        return Body{};
    });
}

bool value_is_legal(Request request, std::uint32_t value) {
    switch (request) {
        case Request::set_vring_num:
            return std::has_single_bit(value) && value <= kMaxRingSize;
        case Request::set_vring_enable:
            return value <= 1;
        default:
            // An index in the available ring.
            return value <= std::numeric_limits<std::uint16_t>::max();
    }
}

Parsed parse_state(Request request, Bytes payload, std::size_t descriptors) {
    if (auto shape = expect_shape(payload, descriptors, {.payload = 8}); !shape) {
        return std::unexpected(shape.error());
    }
    const VringState state{.queue = load<std::uint32_t>(payload, 0),
                           .value = load<std::uint32_t>(payload, 4)};
    if (state.queue >= kQueueCount) {
        return std::unexpected("queue index out of range");
    }
    if (!value_is_legal(request, state.value)) {
        return std::unexpected("illegal ring state value");
    }
    return Body{state};
}

Parsed parse_address(Bytes payload, std::size_t descriptors) {
    if (auto shape = expect_shape(payload, descriptors, {.payload = 40}); !shape) {
        return std::unexpected(shape.error());
    }
    const VringAddress address{.queue = load<std::uint32_t>(payload, 0),
                               .descriptors = load<std::uint64_t>(payload, 8),
                               .used = load<std::uint64_t>(payload, 16),
                               .available = load<std::uint64_t>(payload, 24)};
    if (address.queue >= kQueueCount) {
        return std::unexpected("queue index out of range");
    }
    // The only flag asks for a log of dirty pages, which was not offered.
    if (load<std::uint32_t>(payload, 4) != 0) {
        return std::unexpected("ring flags without the log feature");
    }
    return Body{address};
}

Parsed parse_file(Bytes payload, std::size_t descriptors) {
    if (payload.size() != 8) {
        return std::unexpected("wrong payload size");
    }
    constexpr std::uint64_t kIndexMask = 0xFF;
    constexpr std::uint64_t kNoDescriptor = 1U << 8U;
    const auto value = load<std::uint64_t>(payload, 0);
    if ((value & ~(kIndexMask | kNoDescriptor)) != 0) {
        return std::unexpected("unknown bits beside the queue index");
    }
    const VringFile file{.queue = static_cast<std::uint32_t>(value & kIndexMask),
                         .has_descriptor = (value & kNoDescriptor) == 0};
    if (file.queue >= kQueueCount) {
        return std::unexpected("queue index out of range");
    }
    if (descriptors != (file.has_descriptor ? 1U : 0U)) {
        return std::unexpected("wrong number of file descriptors");
    }
    return Body{file};
}

Parsed parse_memory_table(Bytes payload, std::size_t descriptors) {
    if (payload.size() < 8) {
        return std::unexpected("wrong payload size");
    }
    const auto count = load<std::uint32_t>(payload, 0);
    if (count == 0 || count > kMaxRegions) {
        return std::unexpected("illegal number of memory regions");
    }
    const Shape shape{.payload = 8 + (std::size_t{32} * count), .descriptors = count};
    if (auto checked = expect_shape(payload, descriptors, shape); !checked) {
        return std::unexpected(checked.error());
    }
    std::vector<MemoryRegion> regions;
    for (std::size_t start = 8; start < payload.size(); start += 32) {
        const MemoryRegion region{.guest_address = load<std::uint64_t>(payload, start),
                                  .size = load<std::uint64_t>(payload, start + 8),
                                  .user_address = load<std::uint64_t>(payload, start + 16),
                                  .file_offset = load<std::uint64_t>(payload, start + 24)};
        if (region.size == 0 || overflows(region.guest_address, region.size) ||
            overflows(region.user_address, region.size) ||
            overflows(region.file_offset, region.size)) {
            return std::unexpected("illegal memory region");
        }
        regions.push_back(region);
    }
    return Body{std::move(regions)};
}

Parsed parse_config(Bytes payload, std::size_t descriptors) {
    if (payload.size() < 12) {
        return std::unexpected("wrong payload size");
    }
    const ConfigRange range{.offset = load<std::uint32_t>(payload, 0),
                            .size = load<std::uint32_t>(payload, 4)};
    if (range.size == 0 || range.size > kConfigSize || range.offset > kConfigSize - range.size) {
        return std::unexpected("configuration range out of bounds");
    }
    if (auto shape = expect_shape(payload, descriptors, {.payload = std::size_t{12} + range.size});
        !shape) {
        return std::unexpected(shape.error());
    }
    return Body{range};
}

Parsed parse_body(Request request, Bytes payload, std::size_t descriptors) {
    switch (request) {
        case Request::get_features:
        case Request::set_owner:
        case Request::get_protocol_features:
        case Request::get_queue_num:
            return parse_empty(payload, descriptors, 0);
        case Request::set_backend_req_fd:
            return parse_empty(payload, descriptors, 1);
        case Request::set_features:
        case Request::set_protocol_features:
            return parse_number(payload, descriptors);
        case Request::set_mem_table:
            return parse_memory_table(payload, descriptors);
        case Request::set_vring_num:
        case Request::set_vring_base:
        case Request::get_vring_base:
        case Request::set_vring_enable:
            return parse_state(request, payload, descriptors);
        case Request::set_vring_addr:
            return parse_address(payload, descriptors);
        case Request::set_vring_kick:
        case Request::set_vring_call:
        case Request::set_vring_err:
            return parse_file(payload, descriptors);
        case Request::get_config:
            return parse_config(payload, descriptors);
    }
    // The number came from the socket, so it may be none of the names.
    return std::unexpected("unsupported request");
}

}  // namespace

std::expected<std::size_t, ProtocolError> payload_size(
    std::span<const std::uint8_t, kHeaderSize> header) {
    const auto size = load<std::uint32_t>(header, 8);
    if (size > kMaxPayload) {
        return std::unexpected("payload too long");
    }
    return size;
}

std::expected<Message, ProtocolError> parse_message(std::span<const std::uint8_t> message,
                                                    std::size_t descriptor_count) {
    if (message.size() < kHeaderSize) {
        return std::unexpected("truncated header");
    }
    const Bytes payload = message.subspan(kHeaderSize);
    if (load<std::uint32_t>(message, 8) != payload.size()) {
        return std::unexpected("wrong payload size");
    }
    const auto flags = load<std::uint32_t>(message, 4);
    if ((flags & ~kNeedReplyFlag) != kVersion) {
        return std::unexpected("illegal header flags");
    }
    const auto request = Request{load<std::uint32_t>(message, 0)};
    return parse_body(request, payload, descriptor_count).transform([&](Body body) {
        return Message{.request = request,
                       .needs_reply = (flags & kNeedReplyFlag) != 0,
                       .body = std::move(body)};
    });
}

std::vector<std::uint8_t> make_reply(Request request, std::span<const std::uint8_t> payload) {
    std::vector<std::uint8_t> reply;
    append(reply, std::to_underlying(request));
    append(reply, kVersion | kReplyFlag);
    append(reply, static_cast<std::uint32_t>(payload.size()));
    reply.insert(reply.end(), payload.begin(), payload.end());
    return reply;
}

std::vector<std::uint8_t> make_reply(Request request, std::uint64_t value) {
    std::vector<std::uint8_t> payload;
    append(payload, value);
    return make_reply(request, payload);
}

std::vector<std::uint8_t> make_reply(Request request, VringState state) {
    std::vector<std::uint8_t> payload;
    append(payload, state.queue);
    append(payload, state.value);
    return make_reply(request, payload);
}

}  // namespace nic
