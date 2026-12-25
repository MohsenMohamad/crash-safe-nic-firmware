#include "adapter/split_ring.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "adapter/ring_order.hpp"
#include "adapter/virtio.hpp"

namespace nic {
namespace {

// The available and the used ring start with two 16-bit fields.
constexpr std::size_t kFlagsOffset = 0;
constexpr std::size_t kIndexOffset = 2;
constexpr std::size_t kEntriesOffset = 4;

/// The one place that turns guest bytes into a shared 16-bit field. open() has
/// checked size and alignment.
std::uint16_t& shared_field(std::span<std::uint8_t> ring, std::size_t offset) {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
    return *reinterpret_cast<std::uint16_t*>(ring.subspan(offset, sizeof(std::uint16_t)).data());
}

template <typename T>
T copy_from(std::span<const std::uint8_t> ring, std::size_t offset) {
    T value{};
    const auto field = ring.subspan(offset, sizeof(T));
    std::memcpy(&value, field.data(), field.size());
    return value;
}

template <typename T>
void copy_to(std::span<std::uint8_t> ring, std::size_t offset, const T& value) {
    const auto field = ring.subspan(offset, sizeof(T));
    std::memcpy(field.data(), &value, field.size());
}

std::uint64_t total(const std::vector<std::span<std::uint8_t>>& parts) {
    return std::ranges::fold_left(parts, std::uint64_t{0},
                                  [](std::uint64_t sum, auto part) { return sum + part.size(); });
}

}  // namespace

std::uint64_t readable_size(const Chain& chain) { return total(chain.readable); }
std::uint64_t writable_size(const Chain& chain) { return total(chain.writable); }

std::vector<std::uint8_t> read_bytes(const Chain& chain, std::size_t limit) {
    std::vector<std::uint8_t> bytes;
    for (const auto part : chain.readable) {
        const auto wanted = part.first(std::min(part.size(), limit - bytes.size()));
        bytes.insert(bytes.end(), wanted.begin(), wanted.end());
    }
    return bytes;
}

void write_bytes(const Chain& chain, std::span<const std::uint8_t> bytes) {
    for (const auto part : chain.writable) {
        const auto now = bytes.first(std::min(part.size(), bytes.size()));
        std::ranges::copy(now, part.begin());
        bytes = bytes.subspan(now.size());
    }
}

std::optional<SplitRing> SplitRing::open(const GuestMemory& memory, const RingAddresses& addresses,
                                         std::uint16_t size, std::uint16_t next) {
    const auto descriptors = memory.at_user_address(
        addresses.descriptors, std::uint64_t{size} * sizeof(virtio::Descriptor));
    const auto available = memory.at_user_address(
        addresses.available, kEntriesOffset + (std::uint64_t{size} * sizeof(std::uint16_t)));
    const auto used = memory.at_user_address(
        addresses.used, kEntriesOffset + (std::uint64_t{size} * sizeof(virtio::UsedElement)));
    if (size == 0 || !descriptors || !available || !used) {
        return std::nullopt;
    }
    const auto aligned = [](std::span<std::uint8_t> part, std::size_t alignment) {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
        return reinterpret_cast<std::uintptr_t>(part.data()) % alignment == 0;
    };
    if (!aligned(*descriptors, virtio::kDescriptorAlignment) ||
        !aligned(*available, virtio::kAvailableAlignment) ||
        !aligned(*used, virtio::kUsedAlignment)) {
        return std::nullopt;
    }
    SplitRing ring;
    ring.memory_ = &memory;
    ring.descriptors_ = *descriptors;
    ring.available_ = *available;
    ring.used_ = *used;
    ring.size_ = size;
    ring.next_ = next;
    ring.next_used_ = next;
    return ring;
}

std::expected<std::optional<Chain>, RingError> SplitRing::fetch() {
    const std::uint16_t index = read_available_index(shared_field(available_, kIndexOffset));
    const auto pending = static_cast<std::uint16_t>(index - next_);
    if (pending == 0) {
        return std::nullopt;
    }
    if (pending > size_) {
        return std::unexpected(RingError::pending_count);
    }
    const std::size_t slot = next_ % size_;
    const auto head = copy_from<std::uint16_t>(available_, kEntriesOffset + (2 * slot));
    return read_chain(head).transform([this](Chain chain) {
        ++next_;
        return std::optional{std::move(chain)};
    });
}

std::expected<Chain, RingError> SplitRing::read_chain(std::uint16_t head) const {
    Chain chain{.head = head, .readable = {}, .writable = {}};
    std::uint16_t index = head;
    for (std::uint32_t length = 1;; ++length) {
        if (index >= size_) {
            return std::unexpected(RingError::index);
        }
        if (length > size_) {
            return std::unexpected(RingError::chain_length);
        }
        const auto descriptor = copy_from<virtio::Descriptor>(
            descriptors_, std::size_t{index} * sizeof(virtio::Descriptor));
        std::span<std::uint8_t> bytes;
        if (descriptor.length != 0) {
            const auto found = memory_->at_guest_address(descriptor.address, descriptor.length);
            if (!found) {
                return std::unexpected(RingError::address);
            }
            bytes = *found;
        }
        if ((descriptor.flags & virtio::kDescriptorIndirect) != 0) {
            return std::unexpected(RingError::indirect);
        }
        const bool writable = (descriptor.flags & virtio::kDescriptorWrite) != 0;
        if (!writable && !chain.writable.empty()) {
            return std::unexpected(RingError::order);
        }
        (writable ? chain.writable : chain.readable).push_back(bytes);
        if ((descriptor.flags & virtio::kDescriptorNext) == 0) {
            return chain;
        }
        index = descriptor.next;
    }
}

bool SplitRing::complete(const Chain& chain, std::uint32_t written) {
    const virtio::UsedElement element{.head = chain.head, .length = written};
    const std::size_t slot = next_used_ % size_;
    copy_to(used_, kEntriesOffset + (slot * sizeof(element)), element);
    ++next_used_;
    write_used_index(shared_field(used_, kIndexOffset), next_used_);
    const std::uint16_t flags = read_available_flags(shared_field(available_, kFlagsOffset));
    return (flags & virtio::kNoInterrupt) == 0;
}

}  // namespace nic
