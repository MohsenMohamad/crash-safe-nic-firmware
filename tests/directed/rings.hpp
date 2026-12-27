#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "interface/testbench.hpp"
#include "traffic.hpp"

/// The guest memory of docs/verification/stage-3.md. tests/reference holds its bytes
/// against that page.
namespace directed {

/// Z(`size`, `index`)
[[nodiscard]] Bytes numbered_frame(std::size_t size, std::uint8_t index);
/// 12 bytes 0 and the frame.
[[nodiscard]] Bytes with_header(const Bytes& frame);
/// The same as the driver gets it: `num_buffers` is 1.
[[nodiscard]] Bytes received(const Bytes& frame);

struct Descriptor {
    std::uint64_t address = 0;
    std::uint32_t length = 0;
    std::uint16_t flags = 0;
    std::uint16_t next = 0;
};
inline constexpr std::uint16_t kNext = 1;
inline constexpr std::uint16_t kWritable = 2;
inline constexpr std::uint16_t kIndirect = 4;

inline constexpr std::uint32_t kReceiveBytes = 1'530;

[[nodiscard]] constexpr std::uint64_t descriptor_table(std::uint32_t queue) {
    return 0x100000 + (std::uint64_t{0x4000} * queue);
}
[[nodiscard]] constexpr std::uint64_t available_ring(std::uint32_t queue) {
    return descriptor_table(queue) + 0x1000;
}
[[nodiscard]] constexpr std::uint64_t used_ring(std::uint32_t queue) {
    return descriptor_table(queue) + 0x2000;
}
[[nodiscard]] constexpr std::uint64_t buffer(std::uint32_t queue, std::uint32_t index) {
    return 0x200000 + (std::uint64_t{0x80000} * queue) + (std::uint64_t{0x800} * index);
}

/// The driver side of guest memory. It owns the bytes.
class GuestMemory {
  public:
    static constexpr std::uint64_t kBytes = 0x680000;

    explicit GuestMemory(std::uint16_t ring_size = 256);
    /// Other regions than the one of the page. The bytes start as 0, and each region lies
    /// apart from the others.
    struct Range {
        std::uint64_t address = 0;
        std::uint64_t size = 0;
    };
    GuestMemory(std::uint16_t ring_size, const std::vector<Range>& regions);

    [[nodiscard]] std::vector<nic::GuestRegion> regions();
    [[nodiscard]] nic::RingSetup ring(std::uint32_t queue, std::uint16_t base = 0) const;
    [[nodiscard]] std::uint16_t ring_size() const { return ring_size_; }

    void write(std::uint64_t address, const Bytes& bytes);
    [[nodiscard]] Bytes read(std::uint64_t address, std::size_t size) const;
    void write16(std::uint64_t address, std::uint16_t value);
    [[nodiscard]] std::uint16_t read16(std::uint64_t address) const;

    void describe(std::uint32_t queue, std::uint16_t index, const Descriptor& descriptor);
    /// These descriptors from `head` on, each linked to the next one.
    void link(std::uint32_t queue, std::uint16_t head, std::vector<Descriptor> chain);
    /// The entry of the available ring at this index, and the index itself.
    void put(std::uint32_t queue, std::uint16_t index, std::uint16_t head);
    void set_available(std::uint32_t queue, std::uint16_t index);
    void set_flags(std::uint32_t queue, std::uint16_t flags);
    void set_used(std::uint32_t queue, std::uint16_t index);

    [[nodiscard]] std::uint16_t available(std::uint32_t queue) const;
    [[nodiscard]] std::uint16_t used(std::uint32_t queue) const;
    [[nodiscard]] std::uint16_t used_flags(std::uint32_t queue) const;
    struct Element {
        std::uint32_t head = 0;
        std::uint32_t length = 0;
        bool operator==(const Element&) const = default;
    };
    [[nodiscard]] Element element(std::uint32_t queue, std::uint16_t index) const;

    /// Head `index` with one descriptor for buffer `index`: 1,530 bytes `ff` that the
    /// device may write, or these bytes that it reads. The next entry of the ring.
    void offer_receive(std::uint32_t queue, std::uint16_t head,
                       std::uint32_t length = kReceiveBytes);
    void offer_transmit(std::uint32_t queue, std::uint16_t head, const Bytes& frame);
    /// The command with one writable byte behind it, which starts as `ff`.
    void offer_command(std::uint32_t queue, std::uint16_t head, const Bytes& command);
    /// Any chain, as the next entry of the ring.
    void offer(std::uint32_t queue, std::uint16_t head, std::vector<Descriptor> chain);

  private:
    [[nodiscard]] std::span<std::byte> at(std::uint64_t address, std::size_t size);
    [[nodiscard]] std::span<const std::byte> at(std::uint64_t address, std::size_t size) const;

    struct Region {
        std::uint64_t address = 0;
        std::vector<std::byte> bytes;
    };
    std::uint16_t ring_size_;
    std::vector<Region> regions_;
};

}  // namespace directed
