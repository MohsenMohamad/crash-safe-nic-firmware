#pragma once

#include <sys/mman.h>
#include <unistd.h>

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <span>
#include <stdexcept>
#include <string_view>
#include <vector>

#include "adapter/unique_fd.hpp"

/// Helpers that the unit tests share.
namespace support {

using Bytes = std::vector<std::uint8_t>;

/// Adds a number in little-endian order.
template <std::unsigned_integral T>
void add(Bytes& bytes, T value) {
    for (std::size_t i = 0; i < sizeof(T); ++i) {
        bytes.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
    }
}

template <std::unsigned_integral... T>
Bytes little_endian(T... values) {
    Bytes bytes;
    (add(bytes, values), ...);
    return bytes;
}

inline Bytes join(std::initializer_list<Bytes> parts) {
    Bytes all;
    for (const Bytes& part : parts) {
        all.append_range(part);
    }
    return all;
}

/// "0a 0b" gives two bytes. Spaces are for the reader only.
inline Bytes from_hex(std::string_view text) {
    Bytes bytes;
    unsigned value = 0;
    bool half = false;
    for (const char digit : text) {
        if (digit == ' ') {
            continue;
        }
        const auto place = std::string_view{"0123456789abcdef"}.find(digit);
        if (place == std::string_view::npos) {
            throw std::invalid_argument{"no hexadecimal digit"};
        }
        value = (value << 4U) | static_cast<unsigned>(place);
        if (half) {
            bytes.push_back(static_cast<std::uint8_t>(value & 0xFFU));
        }
        half = !half;
    }
    return bytes;
}

/// Memory in a file, as QEMU shares it.
class SharedMemory {
  public:
    explicit SharedMemory(std::size_t size)
        : file_{::memfd_create("guest", MFD_CLOEXEC)}, size_{size} {
        if (::ftruncate(file_.get(), static_cast<off_t>(size)) != 0) {
            throw std::runtime_error{"ftruncate"};
        }
        start_ = ::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, file_.get(), 0);
        if (start_ == MAP_FAILED) {
            throw std::runtime_error{"mmap"};
        }
    }
    SharedMemory(const SharedMemory&) = delete;
    SharedMemory& operator=(const SharedMemory&) = delete;
    SharedMemory(SharedMemory&&) = delete;
    SharedMemory& operator=(SharedMemory&&) = delete;
    ~SharedMemory() { ::munmap(start_, size_); }

    [[nodiscard]] std::span<std::uint8_t> bytes() const {
        return {static_cast<std::uint8_t*>(start_), size_};
    }
    /// A second descriptor for the same memory.
    [[nodiscard]] nic::UniqueFd file() const { return nic::UniqueFd{::dup(file_.get())}; }

  private:
    nic::UniqueFd file_;
    std::size_t size_;
    void* start_ = nullptr;
};

}  // namespace support
