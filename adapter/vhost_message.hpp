#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>
#include <variant>
#include <vector>

namespace nic {

/// 2P + 1 queues with P = 4. The last one is the control queue.
inline constexpr std::uint32_t kQueueCount = 9;
inline constexpr std::uint32_t kControlQueue = kQueueCount - 1;
inline constexpr std::size_t kConfigSize = 24;

/// The requests of the vhost-user protocol that the mapping needs.
// NOLINTNEXTLINE(performance-enum-size): it is a 32-bit field.
enum class Request : std::uint32_t {
    get_features = 1,
    set_features = 2,
    set_owner = 3,
    set_mem_table = 5,
    set_vring_num = 8,
    set_vring_addr = 9,
    set_vring_base = 10,
    get_vring_base = 11,
    set_vring_kick = 12,
    set_vring_call = 13,
    set_vring_err = 14,
    get_protocol_features = 15,
    set_protocol_features = 16,
    get_queue_num = 17,
    set_vring_enable = 18,
    set_backend_req_fd = 21,
    get_config = 24,
};

struct VringState {
    std::uint32_t queue = 0;
    std::uint32_t value = 0;
};

struct VringAddress {
    std::uint32_t queue = 0;
    std::uint64_t descriptors = 0;
    std::uint64_t used = 0;
    std::uint64_t available = 0;
};

/// `has_descriptor` is false if the front-end wants no notifications.
struct VringFile {
    std::uint32_t queue = 0;
    bool has_descriptor = false;
};

struct MemoryRegion {
    std::uint64_t guest_address = 0;
    std::uint64_t size = 0;
    std::uint64_t user_address = 0;
    std::uint64_t file_offset = 0;
};

struct ConfigRange {
    std::uint32_t offset = 0;
    std::uint32_t size = 0;
};

struct Message {
    Request request{};
    bool needs_reply = false;
    std::variant<std::monostate, std::uint64_t, VringState, VringAddress, VringFile,
                 std::vector<MemoryRegion>, ConfigRange>
        body;
};

inline constexpr std::size_t kHeaderSize = 12;
/// The largest payload is a memory table with eight regions.
inline constexpr std::size_t kMaxRegions = 8;
inline constexpr std::size_t kMaxPayload = 8 + (32 * kMaxRegions);

/// Why a message is refused. The text goes into the log.
using ProtocolError = std::string_view;

/// The payload size that a header announces. Everything else in the header is
/// checked by parse_message().
[[nodiscard]] std::expected<std::size_t, ProtocolError> payload_size(
    std::span<const std::uint8_t, kHeaderSize> header);

/// Checks a complete message with the number of file descriptors that came with
/// it. Every length, index and count is checked here, and every address range is
/// free of overflow. Whether an address is mapped is checked at its use.
[[nodiscard]] std::expected<Message, ProtocolError> parse_message(
    std::span<const std::uint8_t> message, std::size_t descriptor_count);

[[nodiscard]] std::vector<std::uint8_t> make_reply(Request request,
                                                   std::span<const std::uint8_t> payload);
[[nodiscard]] std::vector<std::uint8_t> make_reply(Request request, std::uint64_t value);
[[nodiscard]] std::vector<std::uint8_t> make_reply(Request request, VringState state);

}  // namespace nic
