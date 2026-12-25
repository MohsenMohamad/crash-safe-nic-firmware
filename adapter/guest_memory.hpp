#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "adapter/unique_fd.hpp"
#include "adapter/vhost_message.hpp"

namespace nic {

/// The memory that the guest shares with the device. The guest writes to it at
/// any time, so a value is read once, and the copy is checked and used.
class GuestMemory {
  public:
    GuestMemory() = default;
    GuestMemory(const GuestMemory&) = delete;
    GuestMemory& operator=(const GuestMemory&) = delete;
    GuestMemory(GuestMemory&& other) noexcept;
    GuestMemory& operator=(GuestMemory&& other) noexcept;
    ~GuestMemory();

    /// Maps one file for each region.
    [[nodiscard]] static std::expected<GuestMemory, std::string_view> map(
        std::span<const MemoryRegion> regions, std::span<const UniqueFd> files);

    /// The bytes at an address of the guest, if one region holds all of them.
    [[nodiscard]] std::optional<std::span<std::uint8_t>> at_guest_address(std::uint64_t address,
                                                                          std::uint64_t size) const;
    /// The same for an address of the QEMU process. Only ring addresses use it.
    [[nodiscard]] std::optional<std::span<std::uint8_t>> at_user_address(std::uint64_t address,
                                                                         std::uint64_t size) const;

  private:
    struct Mapping {
        MemoryRegion region;
        std::span<std::uint8_t> bytes;
    };

    [[nodiscard]] std::optional<std::span<std::uint8_t>> find(
        std::uint64_t address, std::uint64_t size, std::uint64_t MemoryRegion::* base) const;

    std::vector<Mapping> mappings_;
};

}  // namespace nic
