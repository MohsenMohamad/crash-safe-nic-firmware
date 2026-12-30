#include "host/random/recording.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <ios>
#include <ostream>
#include <stdexcept>
#include <string>
#include <string_view>

#include "interface/observation.hpp"
#include "interface/registers.h"

namespace nic::random {
namespace {

/// The compiler asks for no name of a kind that is marked `maybe_unused`. A test does.
std::string_view name(Observed kind) {
    switch (kind) {
        case Observed::cpu_start:
            return "cpu_start";
        case Observed::pass_begin:
            return "pass_begin";
        case Observed::pass_end:
            return "pass_end";
        case Observed::wait_begin:
            return "wait_begin";
        case Observed::wait_end:
            return "wait_end";
        case Observed::read:
            return "read";
        case Observed::write:
            return "write";
        case Observed::level:
            return "level";
        case Observed::pending:
            return "pending";
        case Observed::lost:
            return "lost";
        case Observed::fault:
            return "fault";
        case Observed::closed:
            return "closed";
        case Observed::classify_begin:
            return "classify_begin";
        case Observed::classify_end:
            return "classify_end";
        case Observed::config_read:
            return "config_read";
        case Observed::available_index:
            return "available_index";
        case Observed::fetch:
            return "fetch";
        case Observed::dma_begin:
            return "dma_begin";
        case Observed::dma_end:
            return "dma_end";
        case Observed::guest_write:
            return "guest_write";
        case Observed::used_element:
            return "used_element";
        case Observed::used_index:
            return "used_index";
        case Observed::available_flags:
            return "available_flags";
        case Observed::notify:
            return "notify";
        case Observed::config_notify:
            return "config_notify";
        case Observed::frame_sent:
            return "frame_sent";
        case Observed::frame_end:
            return "frame_end";
        case Observed::discard:
            return "discard";
        case Observed::refused:
            return "refused";
    }
    return "unknown";
}

/// Whether the entry shows what a word of the retained RAM holds. An access that is not
/// aligned is a fault and has no effect.
bool shows_retained_word(const Observation& entry) {
    return (entry.kind == Observed::read || entry.kind == Observed::write) &&
           entry.address - RETAINED_BASE < RETAINED_SIZE &&
           entry.address % sizeof(std::uint32_t) == 0;
}

}  // namespace

Recording::Recording(const std::filesystem::path& directory) {
    std::filesystem::create_directories(directory);
    registers_.open(directory / kRegistersFile, std::ios::binary | std::ios::trunc);
    retained_.open(directory / kRetainedFile,
                   std::ios::binary | std::ios::in | std::ios::out | std::ios::trunc);
    retained_ << std::string(RETAINED_SIZE, '\0') << std::flush;
    if (!registers_ || !retained_) {
        throw std::runtime_error{std::format("cannot write into {}", directory.string())};
    }
}

void Recording::observe(const Observation& entry) noexcept {
    registers_ << R"({"number":)" << entry.number << R"(,"time_ns":)" << entry.time_ns
               << R"(,"kind":")" << name(entry.kind) << R"(","address":)" << entry.address
               << R"(,"value":)" << entry.value << R"(,"guest":)" << entry.guest << "}\n"
               << std::flush;
    if (shows_retained_word(entry)) {
        std::array<char, sizeof(entry.value)> bytes{};
        for (std::size_t i = 0; i < bytes.size(); ++i) {
            bytes.at(i) = static_cast<char>((entry.value >> (8 * i)) & 0xFFU);
        }
        retained_.seekp(entry.address - RETAINED_BASE);
        retained_.write(bytes.data(), bytes.size()) << std::flush;
    }
}

void Recording::finish() {
    if (!registers_ || !retained_) {
        throw std::runtime_error{"the files of --save are not complete"};
    }
}

}  // namespace nic::random
