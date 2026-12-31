#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "interface/testbench.hpp"

/// The smallest legal driver of docs/spec/host-interface.md, Rings.
namespace nic::explore {

/// Rings of a few entries at fixed addresses. Entry `n` of a ring always uses the same
/// descriptors and buffers, so the memory follows from the indices.
class Guest {
  public:
    static constexpr std::uint16_t kEntries = 4;
    static constexpr std::uint32_t kLongestCommand = 64;

    explicit Guest(std::uint32_t queues);

    [[nodiscard]] std::vector<GuestRegion> regions();
    [[nodiscard]] static RingSetup ring(std::uint32_t queue);

    /// A buffer for a received frame.
    void offer_buffer(std::uint32_t queue);
    /// A frame to send, without data.
    void offer_frame(std::uint32_t queue);
    void offer_command(std::uint32_t queue, std::span<const std::uint8_t> command);

    /// The memory of a driver that starts again.
    void clear();

    /// Everything that can change.
    [[nodiscard]] const std::vector<std::byte>& bytes() const { return bytes_; }
    void restore(std::span<const std::byte> bytes);

  private:
    [[nodiscard]] static std::size_t place(std::uint32_t queue, std::size_t offset);
    template <std::size_t Size>
    void store(std::size_t place, std::uint64_t value);
    void describe(std::uint32_t queue, std::uint16_t descriptor, std::uint32_t length,
                  std::uint16_t flags);
    void offer(std::uint32_t queue, std::uint16_t head);
    void offer_one(std::uint32_t queue, std::uint16_t flags);

    std::vector<std::byte> bytes_;
};

}  // namespace nic::explore
