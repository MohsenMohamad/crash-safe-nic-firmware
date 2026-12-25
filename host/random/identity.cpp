#include "host/random/identity.hpp"

#include <elf.h>
#include <link.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <span>
#include <string>

#include "host/random/commit.hpp"
#include "host/random/replay.hpp"

namespace nic::random {
namespace {

constexpr std::size_t kAlignment = 4;

std::size_t aligned(std::size_t size) { return (size + kAlignment - 1) / kAlignment * kAlignment; }

/// The hexadecimal digits of the note that the linker option --build-id writes.
std::string build_id_of(std::span<const std::byte> notes) {
    while (notes.size() >= sizeof(ElfW(Nhdr))) {
        ElfW(Nhdr) note{};
        std::memcpy(&note, notes.data(), sizeof(note));
        const std::size_t begin = sizeof(note) + aligned(note.n_namesz);
        const std::size_t size = aligned(note.n_descsz);
        if (begin + size > notes.size()) {
            break;
        }
        if (note.n_type == NT_GNU_BUILD_ID) {
            std::string digits;
            for (const std::byte byte : notes.subspan(begin, note.n_descsz)) {
                digits += std::format("{:02x}", std::to_integer<unsigned>(byte));
            }
            return digits;
        }
        notes = notes.subspan(begin + size);
    }
    return {};
}

/// Is called for the program first, and ends there.
int read_program(dl_phdr_info* program, std::size_t /*size*/, void* result) {
    for (const ElfW(Phdr) & part : std::span{program->dlpi_phdr, program->dlpi_phnum}) {
        if (part.p_type != PT_NOTE) {
            continue;
        }
        // The loader gives a number.
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast,performance-no-int-to-ptr)
        const auto* notes = reinterpret_cast<const std::byte*>(program->dlpi_addr + part.p_vaddr);
        if (std::string id = build_id_of({notes, part.p_memsz}); !id.empty()) {
            *static_cast<std::string*>(result) = std::move(id);
            break;
        }
    }
    return 1;
}

}  // namespace

Identity this_program() {
    Identity identity{.commit = std::string{kCommit}, .build = "unknown"};
    dl_iterate_phdr(read_program, &identity.build);
    return identity;
}

}  // namespace nic::random
