#include "host/explore/guest.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "host/reference/ring.hpp"
#include "interface/testbench.hpp"

namespace nic::explore {
namespace {

constexpr std::uint64_t kBase = 0x10000;
/// A command has two descriptors.
constexpr std::size_t kDescriptors = std::size_t{2} * Guest::kEntries;
constexpr std::size_t kDescriptorBytes = 16;
constexpr std::size_t kAvailable = kDescriptors * kDescriptorBytes;
constexpr std::size_t kUsed = kAvailable + 32;
constexpr std::size_t kBuffers = kUsed + 96;
constexpr std::size_t kBufferBytes = Guest::kLongestCommand;
constexpr std::size_t kQueueBytes = kBuffers + (kDescriptors * kBufferBytes);
constexpr std::uint16_t kRingSize = kDescriptors;

constexpr std::uint16_t kNext = 1;
constexpr std::uint16_t kWritable = 2;

}  // namespace

Guest::Guest(std::uint32_t queues) : bytes_(queues * kQueueBytes) {}

std::vector<GuestRegion> Guest::regions() { return {{.address = kBase, .bytes = bytes_}}; }

RingSetup Guest::ring(std::uint32_t queue) {
    return {.descriptors = kBase + place(queue, 0),
            .available = kBase + place(queue, kAvailable),
            .used = kBase + place(queue, kUsed),
            .size = kRingSize,
            .base = 0};
}

void Guest::restore(std::span<const std::byte> bytes) { std::ranges::copy(bytes, bytes_.begin()); }

std::size_t Guest::place(std::uint32_t queue, std::size_t offset) {
    return (queue * kQueueBytes) + offset;
}

template <std::size_t Size>
void Guest::store(std::size_t place, std::uint64_t value) {
    for (std::byte& byte : std::span{bytes_}.subspan(place, Size)) {
        byte = static_cast<std::byte>(value);
        value >>= 8U;
    }
}

void Guest::describe(std::uint32_t queue, std::uint16_t descriptor, std::uint32_t length,
                     std::uint16_t flags) {
    const std::size_t at = place(queue, descriptor * kDescriptorBytes);
    store<8>(at, kBase + place(queue, kBuffers + (descriptor * kBufferBytes)));
    store<4>(at + 8, length);
    store<2>(at + 12, flags);
    store<2>(at + 14, descriptor + 1U);
}

void Guest::offer(std::uint32_t queue, std::uint16_t head) {
    const std::size_t index = place(queue, kAvailable + 2);
    const auto next =
        static_cast<std::uint16_t>(std::to_integer<unsigned>(bytes_.at(index)) |
                                   (std::to_integer<unsigned>(bytes_.at(index + 1)) << 8U));
    store<2>(place(queue, kAvailable + 4 + (std::size_t{2} * (next % kRingSize))), head);
    store<2>(index, next + 1U);
}

void Guest::clear() { std::ranges::fill(bytes_, std::byte{0}); }

void Guest::offer_buffer(std::uint32_t queue) { offer_one(queue, kWritable); }

void Guest::offer_frame(std::uint32_t queue) { offer_one(queue, 0); }

void Guest::offer_one(std::uint32_t queue, std::uint16_t flags) {
    const std::size_t index = place(queue, kAvailable + 2);
    const auto entry =
        static_cast<std::uint16_t>(std::to_integer<unsigned>(bytes_.at(index)) % kEntries);
    describe(queue, entry, reference::kHeaderBytes + reference::kShortestFrame, flags);
    offer(queue, entry);
}

void Guest::offer_command(std::uint32_t queue, std::span<const std::uint8_t> command) {
    const std::size_t index = place(queue, kAvailable + 2);
    const auto entry =
        static_cast<std::uint16_t>(std::to_integer<unsigned>(bytes_.at(index)) % kEntries * 2);
    describe(queue, entry, static_cast<std::uint32_t>(command.size()), kNext);
    describe(queue, entry + 1, 1, kWritable);
    std::ranges::transform(
        command, std::span{bytes_}.subspan(place(queue, kBuffers + (entry * kBufferBytes))).begin(),
        [](std::uint8_t byte) { return std::byte{byte}; });
    offer(queue, entry);
}

}  // namespace nic::explore
