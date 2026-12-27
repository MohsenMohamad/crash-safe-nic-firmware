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

#include "adapter/memory_table.hpp"
#include "adapter/ring_order.hpp"
#include "adapter/virtio.hpp"

namespace nic {
namespace {

// The available and the used ring start with two 16-bit fields.
constexpr std::size_t kFlagsOffset = 0;
constexpr std::size_t kIndexOffset = 2;
constexpr std::size_t kEntriesOffset = 4;
static_assert(kIndexOffset == RingParts::USED_INDEX_OFFSET);

bool aligned(std::span<std::uint8_t> part, std::size_t alignment) {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
    return reinterpret_cast<std::uintptr_t>(part.data()) % alignment == 0;
}

/// The one place that turns guest bytes into a shared 16-bit field. RingParts::at() has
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

std::uint64_t total_size(std::span<const Buffer> buffers) {
    return std::ranges::fold_left(
        buffers, std::uint64_t{0},
        [](std::uint64_t sum, const Buffer& buffer) { return sum + buffer.length; });
}

std::optional<Chain> locate(const CheckedChain& chain, const MemoryTable& memory) {
    Chain found{.head = chain.head, .readable = {}, .writable = {}};
    const auto add = [&memory](const std::vector<Buffer>& buffers, auto& parts) {
        return std::ranges::all_of(buffers, [&](const Buffer& buffer) {
            const auto bytes = buffer.length == 0
                                   ? std::span<std::uint8_t>{}
                                   : memory.at_guest_address(buffer.address, buffer.length);
            parts.push_back(bytes.value_or(std::span<std::uint8_t>{}));
            return bytes.has_value();
        });
    };
    if (!add(chain.readable, found.readable) || !add(chain.writable, found.writable)) {
        return std::nullopt;
    }
    return found;
}

// --- The ring in guest memory

std::uint64_t RingParts::descriptor_bytes(std::uint16_t size) {
    return std::uint64_t{size} * sizeof(virtio::Descriptor);
}
std::uint64_t RingParts::available_bytes(std::uint16_t size) {
    return kEntriesOffset + (std::uint64_t{size} * sizeof(std::uint16_t));
}
std::uint64_t RingParts::used_bytes(std::uint16_t size) { return used_element_offset(size); }
std::uint64_t RingParts::used_element_offset(std::uint32_t slot) {
    return kEntriesOffset + (std::uint64_t{slot} * sizeof(virtio::UsedElement));
}

std::optional<RingParts> RingParts::at(std::span<std::uint8_t> descriptors,
                                       std::span<std::uint8_t> available,
                                       std::span<std::uint8_t> used, std::uint16_t size) {
    if (size == 0 || descriptors.size() < descriptor_bytes(size) ||
        available.size() < available_bytes(size) || used.size() < used_bytes(size) ||
        !aligned(available, alignof(std::uint16_t)) || !aligned(used, alignof(std::uint16_t))) {
        return std::nullopt;
    }
    RingParts parts;
    parts.descriptors_ = descriptors;
    parts.available_ = available;
    parts.used_ = used;
    parts.size_ = size;
    return parts;
}

std::uint16_t RingParts::available_index() const {
    return read_available_index(shared_field(available_, kIndexOffset));
}
std::uint16_t RingParts::available_flags() const {
    return read_available_flags(shared_field(available_, kFlagsOffset));
}
std::uint16_t RingParts::used_index() const {
    return read_used_index(shared_field(used_, kIndexOffset));
}
void RingParts::set_used_index(std::uint16_t index) const {
    write_used_index(shared_field(used_, kIndexOffset), index);
}

void RingParts::write_element(std::uint32_t slot, const virtio::UsedElement& element) const {
    copy_to(used_, used_element_offset(slot), element);
}

std::expected<std::optional<CheckedChain>, RingError> RingParts::look(
    std::uint16_t available, std::uint16_t next, const MemoryTable& memory) const {
    const auto pending = static_cast<std::uint16_t>(available - next);  // RNG-01
    if (pending == 0) {
        return std::nullopt;
    }
    if (pending > size_) {
        return std::unexpected(RingError::pending_count);
    }
    const auto head = copy_from<std::uint16_t>(
        available_, kEntriesOffset + (std::size_t{slot(next)} * sizeof(std::uint16_t)));
    return read_chain(head, memory).transform([](CheckedChain chain) {
        return std::optional{std::move(chain)};
    });
}

std::expected<CheckedChain, RingError> RingParts::read_chain(std::uint16_t head,
                                                             const MemoryTable& memory) const {
    if (head >= size_) {
        return std::unexpected(RingError::index);
    }
    CheckedChain chain{.head = head, .readable = {}, .writable = {}};
    std::uint16_t index = head;
    for (std::uint32_t length = 0; length < size_; ++length) {
        // One copy, because the driver can change the descriptor at any time.
        const auto descriptor = copy_from<virtio::Descriptor>(
            descriptors_, std::size_t{index} * sizeof(virtio::Descriptor));
        if (const auto error = check(descriptor, !chain.writable.empty(), memory)) {
            return std::unexpected(*error);
        }
        const bool writable = (descriptor.flags & virtio::kDescriptorWrite) != 0;
        (writable ? chain.writable : chain.readable)
            .push_back({.address = descriptor.address, .length = descriptor.length});
        if ((descriptor.flags & virtio::kDescriptorNext) == 0) {
            return chain;
        }
        index = descriptor.next;
    }
    return std::unexpected(RingError::chain_length);
}

/// The lowest cause code of one descriptor. Its `next` is one of its fields.
std::optional<RingError> RingParts::check(const virtio::Descriptor& descriptor,
                                          bool behind_writable, const MemoryTable& memory) const {
    if ((descriptor.flags & virtio::kDescriptorNext) != 0 && descriptor.next >= size_) {
        return RingError::index;
    }
    if (descriptor.length != 0 && !memory.at_guest_address(descriptor.address, descriptor.length)) {
        return RingError::address;
    }
    if ((descriptor.flags & virtio::kDescriptorIndirect) != 0) {
        return RingError::indirect;
    }
    if ((descriptor.flags & virtio::kDescriptorWrite) == 0 && behind_writable) {
        return RingError::order;
    }
    return std::nullopt;
}

std::optional<RingParts> find_ring(const RingSetup& ring, const MemoryTable& memory) {
    const auto descriptors =
        memory.at_guest_address(ring.descriptors, RingParts::descriptor_bytes(ring.size));
    const auto available =
        memory.at_guest_address(ring.available, RingParts::available_bytes(ring.size));
    const auto used = memory.at_guest_address(ring.used, RingParts::used_bytes(ring.size));
    const bool aligned = ring.descriptors % virtio::kDescriptorAlignment == 0 &&
                         ring.available % virtio::kAvailableAlignment == 0 &&
                         ring.used % virtio::kUsedAlignment == 0;
    if (!descriptors || !available || !used || !aligned) {
        return std::nullopt;
    }
    return RingParts::at(*descriptors, *available, *used, ring.size);
}

// --- The ring with the indices of the device

std::optional<SplitRing> SplitRing::open(const GuestMemory& memory, const RingAddresses& addresses,
                                         std::uint16_t size, std::uint16_t next) {
    const auto descriptors =
        memory.at_user_address(addresses.descriptors, RingParts::descriptor_bytes(size));
    const auto available =
        memory.at_user_address(addresses.available, RingParts::available_bytes(size));
    const auto used = memory.at_user_address(addresses.used, RingParts::used_bytes(size));
    if (!descriptors || !available || !used ||
        !aligned(*descriptors, virtio::kDescriptorAlignment) ||
        !aligned(*available, virtio::kAvailableAlignment) ||
        !aligned(*used, virtio::kUsedAlignment)) {
        return std::nullopt;
    }
    return RingParts::at(*descriptors, *available, *used, size)
        .transform([&](const RingParts& parts) { return SplitRing{memory.table(), parts, next}; });
}

std::expected<std::optional<Chain>, RingError> SplitRing::fetch() {
    const auto found = parts_.look(parts_.available_index(), next_, *memory_);
    if (!found) {
        return std::unexpected(found.error());
    }
    if (!*found) {
        return std::nullopt;
    }
    ++next_;
    return locate(**found, *memory_);
}

bool SplitRing::complete(const Chain& chain, std::uint32_t written) {
    parts_.write_element(parts_.slot(next_used_), {.head = chain.head, .length = written});
    ++next_used_;
    parts_.set_used_index(next_used_);
    return (parts_.available_flags() & virtio::kNoInterrupt) == 0;
}

}  // namespace nic
