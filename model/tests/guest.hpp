#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

#include "adapter/virtio.hpp"
#include "interface/testbench.hpp"

namespace nic {

using virtio::Descriptor;
using virtio::UsedElement;

constexpr std::uint16_t kNext = 1;
constexpr std::uint16_t kWrite = 2;
constexpr std::uint16_t kIndirect = 4;

/// One region of guest memory with the driver's view of it.
class GuestRam {
  public:
    static constexpr std::uint64_t BASE = 0x100000;
    static constexpr std::size_t SIZE = 0x40000;

    explicit GuestRam(std::uint64_t base = BASE, std::size_t size = SIZE)
        : base_{base}, own_(size), bytes_{own_} {}
    /// Memory of someone else, who keeps it.
    GuestRam(std::uint64_t base, std::span<std::byte> bytes) : base_{base}, bytes_{bytes} {}
    GuestRam(const GuestRam&) = delete;
    GuestRam& operator=(const GuestRam&) = delete;
    GuestRam(GuestRam&&) = delete;
    GuestRam& operator=(GuestRam&&) = delete;
    ~GuestRam() = default;

    [[nodiscard]] GuestRegion region() { return {.address = base_, .bytes = bytes_}; }
    [[nodiscard]] std::span<std::byte> at(std::uint64_t address, std::size_t size) {
        return bytes_.subspan(address - base_, size);
    }
    template <typename T>
    void store(std::uint64_t address, const T& value) {
        std::memcpy(at(address, sizeof(T)).data(), &value, sizeof(T));
    }
    template <typename T>
    [[nodiscard]] T load(std::uint64_t address) {
        T value{};
        std::memcpy(&value, at(address, sizeof(T)).data(), sizeof(T));
        return value;
    }
    [[nodiscard]] std::vector<std::uint8_t> read(std::uint64_t address, std::size_t size) {
        std::vector<std::uint8_t> copy(size);
        std::ranges::copy(at(address, size), std::as_writable_bytes(std::span{copy}).begin());
        return copy;
    }
    void write(std::uint64_t address, std::span<const std::uint8_t> bytes) {
        std::ranges::copy(std::as_bytes(bytes), at(address, bytes.size()).begin());
    }

  private:
    std::uint64_t base_;
    std::vector<std::byte> own_;
    std::span<std::byte> bytes_;
};

/// The driver side of one ring.
class DriverRing {
  public:
    static constexpr std::uint64_t BYTES = 0x2000;  ///< Enough for 256 entries.

    /// Both indices of the driver start at `base`, and so does the used index.
    DriverRing(GuestRam& ram, std::uint64_t place, std::uint16_t size, std::uint16_t base = 0)
        : ram_{&ram},
          setup_{.descriptors = place,
                 .available = place + 0x1000,
                 .used = place + 0x1400,
                 .size = size,
                 .base = base},
          available_{base} {
        publish(base);
        ram_->store(setup_.used + 2, base);
    }

    [[nodiscard]] const RingSetup& setup() const { return setup_; }

    void describe(std::uint32_t index, const Descriptor& descriptor) {
        ram_->store(setup_.descriptors + (std::uint64_t{index} * sizeof(Descriptor)), descriptor);
    }
    /// Offers the chain that begins at `head`.
    void offer(std::uint16_t head) {
        ram_->store(setup_.available + 4 + (std::uint64_t{2} * (available_ % setup_.size)), head);
        publish(static_cast<std::uint16_t>(available_ + 1));
    }
    void publish(std::uint16_t index) {
        available_ = index;
        ram_->store(setup_.available + 2, index);
    }
    void suppress_notifications(bool on) {
        ram_->store(setup_.available, static_cast<std::uint16_t>(on ? 1 : 0));
    }

    [[nodiscard]] std::uint16_t used_index() { return ram_->load<std::uint16_t>(setup_.used + 2); }
    [[nodiscard]] UsedElement used(std::uint32_t slot) {
        return ram_->load<UsedElement>(setup_.used + 4 + (std::uint64_t{slot} * 8));
    }

  private:
    GuestRam* ram_;
    RingSetup setup_;
    std::uint16_t available_;
};

}  // namespace nic
