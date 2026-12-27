#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace nic {

/// A region of guest memory that this process can reach.
struct MappedRegion {
    std::uint64_t guest_address = 0;
    std::uint64_t user_address = 0;  ///< In the QEMU process. Only ring addresses use it.
    std::span<std::uint8_t> bytes;
};

/// Finds the bytes of guest memory, and does not own them. A copy finds the same bytes.
class MemoryTable {
  public:
    MemoryTable() = default;
    explicit MemoryTable(std::vector<MappedRegion> regions) : regions_{std::move(regions)} {}

    /// The bytes at an address of the guest, if one region holds all of them.
    [[nodiscard]] std::optional<std::span<std::uint8_t>> at_guest_address(std::uint64_t address,
                                                                          std::uint64_t size) const;
    /// The same for an address of the QEMU process.
    [[nodiscard]] std::optional<std::span<std::uint8_t>> at_user_address(std::uint64_t address,
                                                                         std::uint64_t size) const;

    /// The guest address of an address of the QEMU process.
    [[nodiscard]] std::optional<std::uint64_t> guest_address_of(std::uint64_t user_address) const;
    [[nodiscard]] std::span<const MappedRegion> regions() const { return regions_; }

  private:
    [[nodiscard]] std::optional<std::span<std::uint8_t>> find(
        std::uint64_t address, std::uint64_t size, std::uint64_t MappedRegion::* base) const;

    std::vector<MappedRegion> regions_;
};

}  // namespace nic
