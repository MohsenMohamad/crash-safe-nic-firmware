#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <vector>

#include "adapter/guest_memory.hpp"
#include "adapter/memory_table.hpp"
#include "adapter/virtio.hpp"
#include "interface/testbench.hpp"

namespace nic {

/// The cause codes of rules RNG-10 to RNG-16.
enum class RingError : std::uint8_t {
    pending_count = 1,
    index = 2,
    chain_length = 3,
    address = 4,
    indirect = 5,
    order = 6,
    size = 7,
};

/// A checked descriptor chain. The spans point into guest memory.
struct Chain {
    std::uint16_t head = 0;
    std::vector<std::span<std::uint8_t>> readable;
    std::vector<std::span<std::uint8_t>> writable;
};

/// Copies at most `limit` bytes. A chain may name more memory than it is worth
/// copying, because its descriptors may overlap.
[[nodiscard]] std::vector<std::uint8_t> read_bytes(const Chain& chain, std::size_t limit);
[[nodiscard]] std::uint64_t readable_size(const Chain& chain);
[[nodiscard]] std::uint64_t writable_size(const Chain& chain);
/// The caller has checked writable_size().
void write_bytes(const Chain& chain, std::span<const std::uint8_t> bytes);

/// A buffer as its descriptor names it.
struct Buffer {
    std::uint64_t address = 0;  ///< Of the guest. Not checked if the length is 0.
    std::uint32_t length = 0;
};

/// A chain that passed the checks, in guest addresses.
struct CheckedChain {
    std::uint16_t head = 0;
    std::vector<Buffer> readable;
    std::vector<Buffer> writable;
};

/// The bytes of the chain, nothing if `memory` does not have all of them. The table in which
/// the chain was checked has them.
[[nodiscard]] std::optional<Chain> locate(const CheckedChain& chain, const MemoryTable& memory);
[[nodiscard]] std::uint64_t total_size(std::span<const Buffer> buffers);

struct RingAddresses {
    std::uint64_t descriptors = 0;
    std::uint64_t available = 0;
    std::uint64_t used = 0;

    bool operator==(const RingAddresses&) const = default;
};

/// The three parts of a split ring in guest memory, for as long as that stays mapped. The
/// indices of the device are not here, so the caller decides where a chain is taken from and
/// returned to.
class RingParts {
  public:
    /// Nothing if the size is 0, a part is too short for it, or a shared field is unaligned.
    [[nodiscard]] static std::optional<RingParts> at(std::span<std::uint8_t> descriptors,
                                                     std::span<std::uint8_t> available,
                                                     std::span<std::uint8_t> used,
                                                     std::uint16_t size);

    /// The bytes of each part for a ring of this size, and places in the used ring.
    [[nodiscard]] static std::uint64_t descriptor_bytes(std::uint16_t size);
    [[nodiscard]] static std::uint64_t available_bytes(std::uint16_t size);
    [[nodiscard]] static std::uint64_t used_bytes(std::uint16_t size);
    [[nodiscard]] static std::uint64_t used_element_offset(std::uint32_t slot);
    static constexpr std::uint64_t USED_INDEX_OFFSET = 2;

    [[nodiscard]] std::uint16_t size() const { return size_; }
    /// The slot of an index, which counts on modulo 2^16.
    [[nodiscard]] std::uint32_t slot(std::uint16_t index) const { return index % size_; }

    // The functions of ring_order.hpp on this ring.
    [[nodiscard]] std::uint16_t available_index() const;
    [[nodiscard]] std::uint16_t available_flags() const;
    [[nodiscard]] std::uint16_t used_index() const;
    void set_used_index(std::uint16_t index) const;

    void write_element(std::uint32_t slot, const virtio::UsedElement& element) const;

    /// The chain at `next`, nothing if the ring is empty, or the first error in the order of
    /// the specification without RNG-16. `available` is what available_index() has returned.
    [[nodiscard]] std::expected<std::optional<CheckedChain>, RingError> look(
        std::uint16_t available, std::uint16_t next, const MemoryTable& memory) const;

  private:
    RingParts() = default;
    [[nodiscard]] std::expected<CheckedChain, RingError> read_chain(
        std::uint16_t head, const MemoryTable& memory) const;
    [[nodiscard]] std::optional<RingError> check(const virtio::Descriptor& descriptor,
                                                 bool behind_writable,
                                                 const MemoryTable& memory) const;

    std::span<std::uint8_t> descriptors_;
    std::span<std::uint8_t> available_;
    std::span<std::uint8_t> used_;
    std::uint16_t size_ = 0;
};

/// The ring of a queue as Stimulus::set_ring gives it, nothing if a part of it is outside
/// guest memory or unaligned.
[[nodiscard]] std::optional<RingParts> find_ring(const RingSetup& ring, const MemoryTable& memory);

/// The device side of one split ring, for as long as its memory stays mapped.
class SplitRing {
  public:
    /// `next` is the next index to fetch. The device returns every chain before
    /// it stops, so the used index has the same value.
    /// Returns nothing if a part of the ring is outside guest memory or unaligned.
    [[nodiscard]] static std::optional<SplitRing> open(const GuestMemory& memory,
                                                       const RingAddresses& addresses,
                                                       std::uint16_t size, std::uint16_t next);

    /// The next chain, nothing if the ring is empty, or the first error in the
    /// order of the specification. A bad chain is not fetched.
    [[nodiscard]] std::expected<std::optional<Chain>, RingError> fetch();

    /// Returns the oldest fetched chain. True if the driver wants a notification
    /// (RNG-03).
    [[nodiscard]] bool complete(const Chain& chain, std::uint32_t written);

    [[nodiscard]] std::uint16_t next() const { return next_; }

  private:
    SplitRing(const MemoryTable& memory, const RingParts& parts, std::uint16_t next)
        : memory_{&memory}, parts_{parts}, next_{next}, next_used_{next} {}

    const MemoryTable* memory_;
    RingParts parts_;
    std::uint16_t next_;
    std::uint16_t next_used_;
};

}  // namespace nic
