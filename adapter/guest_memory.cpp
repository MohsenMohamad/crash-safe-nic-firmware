#include "adapter/guest_memory.hpp"

#include <sys/mman.h>
#include <sys/stat.h>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

namespace nic {

GuestMemory::GuestMemory(GuestMemory&& other) noexcept
    : mappings_{std::exchange(other.mappings_, {})} {}

GuestMemory& GuestMemory::operator=(GuestMemory&& other) noexcept {
    std::swap(mappings_, other.mappings_);
    return *this;
}

GuestMemory::~GuestMemory() {
    for (const Mapping& mapping : mappings_) {
        ::munmap(mapping.bytes.data(), mapping.bytes.size());
    }
}

std::expected<GuestMemory, std::string_view> GuestMemory::map(std::span<const MemoryRegion> regions,
                                                              std::span<const UniqueFd> files) {
    GuestMemory memory;
    for (std::size_t i = 0; i < regions.size(); ++i) {
        const MemoryRegion& region = regions[i];
        // A page behind the end of the file would end the process with SIGBUS.
        struct stat status{};
        if (::fstat(files[i].get(), &status) != 0 || status.st_size < 0 ||
            region.file_offset + region.size > static_cast<std::uint64_t>(status.st_size)) {
            return std::unexpected("memory region outside its file");
        }
        // mmap wants an offset at a page boundary, so the mapping starts at 0.
        const std::size_t length = region.file_offset + region.size;
        void* start =
            ::mmap(nullptr, length, PROT_READ | PROT_WRITE, MAP_SHARED, files[i].get(), 0);
        if (start == MAP_FAILED) {
            return std::unexpected("memory region cannot be mapped");
        }
        memory.mappings_.push_back(
            {.region = region, .bytes = {static_cast<std::uint8_t*>(start), length}});
    }
    return memory;
}

std::optional<std::span<std::uint8_t>> GuestMemory::at_guest_address(std::uint64_t address,
                                                                     std::uint64_t size) const {
    return find(address, size, &MemoryRegion::guest_address);
}

std::optional<std::span<std::uint8_t>> GuestMemory::at_user_address(std::uint64_t address,
                                                                    std::uint64_t size) const {
    return find(address, size, &MemoryRegion::user_address);
}

std::optional<std::span<std::uint8_t>> GuestMemory::find(std::uint64_t address, std::uint64_t size,
                                                         std::uint64_t MemoryRegion::* base) const {
    for (const Mapping& mapping : mappings_) {
        const MemoryRegion& region = mapping.region;
        // Written with differences only, so that nothing can wrap.
        if (address >= region.*base && address - region.*base <= region.size &&
            size <= region.size - (address - region.*base)) {
            return mapping.bytes.subspan(region.file_offset + (address - region.*base), size);
        }
    }
    return std::nullopt;
}

}  // namespace nic
