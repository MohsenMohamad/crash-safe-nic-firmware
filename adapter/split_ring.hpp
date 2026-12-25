#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <vector>

#include "adapter/guest_memory.hpp"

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

struct RingAddresses {
    std::uint64_t descriptors = 0;
    std::uint64_t available = 0;
    std::uint64_t used = 0;
};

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
    SplitRing() = default;
    [[nodiscard]] std::expected<Chain, RingError> read_chain(std::uint16_t head) const;

    const GuestMemory* memory_ = nullptr;
    std::span<std::uint8_t> descriptors_;
    std::span<std::uint8_t> available_;
    std::span<std::uint8_t> used_;
    std::uint16_t size_ = 0;
    std::uint16_t next_ = 0;
    std::uint16_t next_used_ = 0;
};

}  // namespace nic
