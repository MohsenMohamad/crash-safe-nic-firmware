#include "adapter/memory_table.hpp"

#include <cstdint>
#include <optional>
#include <span>

namespace nic {

std::optional<std::span<std::uint8_t>> MemoryTable::at_guest_address(std::uint64_t address,
                                                                     std::uint64_t size) const {
    return find(address, size, &MappedRegion::guest_address);
}

std::optional<std::span<std::uint8_t>> MemoryTable::at_user_address(std::uint64_t address,
                                                                    std::uint64_t size) const {
    return find(address, size, &MappedRegion::user_address);
}

std::optional<std::uint64_t> MemoryTable::guest_address_of(std::uint64_t user_address) const {
    for (const MappedRegion& region : regions_) {
        if (user_address >= region.user_address &&
            user_address - region.user_address < region.bytes.size()) {
            return region.guest_address + (user_address - region.user_address);
        }
    }
    return std::nullopt;
}

std::optional<std::span<std::uint8_t>> MemoryTable::find(std::uint64_t address, std::uint64_t size,
                                                         std::uint64_t MappedRegion::* base) const {
    for (const MappedRegion& region : regions_) {
        // Written with differences only, so that nothing can wrap.
        if (address >= region.*base && address - region.*base <= region.bytes.size() &&
            size <= region.bytes.size() - (address - region.*base)) {
            return region.bytes.subspan(address - region.*base, size);
        }
    }
    return std::nullopt;
}

}  // namespace nic
