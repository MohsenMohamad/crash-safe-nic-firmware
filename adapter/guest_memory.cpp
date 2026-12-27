#include "adapter/guest_memory.hpp"

#include <sys/mman.h>
#include <sys/stat.h>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace nic {

GuestMemory::GuestMemory(GuestMemory&& other) noexcept
    : mappings_{std::exchange(other.mappings_, {})}, table_{std::exchange(other.table_, {})} {}

GuestMemory& GuestMemory::operator=(GuestMemory&& other) noexcept {
    std::swap(mappings_, other.mappings_);
    std::swap(table_, other.table_);
    return *this;
}

GuestMemory::~GuestMemory() {
    for (const std::span<std::uint8_t> mapping : mappings_) {
        ::munmap(mapping.data(), mapping.size());
    }
}

std::expected<GuestMemory, std::string_view> GuestMemory::map(std::span<const MemoryRegion> regions,
                                                              std::span<const UniqueFd> files) {
    GuestMemory memory;
    std::vector<MappedRegion> mapped;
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
        memory.mappings_.emplace_back(static_cast<std::uint8_t*>(start), length);
        mapped.push_back(
            {.guest_address = region.guest_address,
             .user_address = region.user_address,
             .bytes = memory.mappings_.back().subspan(region.file_offset, region.size)});
    }
    memory.table_ = MemoryTable{std::move(mapped)};
    return memory;
}

}  // namespace nic
