#include "rings.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

#include "interface/testbench.hpp"
#include "traffic.hpp"

namespace directed {
namespace {

Bytes little_endian(std::uint64_t value, std::size_t size) {
    Bytes bytes;
    for (std::size_t i = 0; i < size; ++i) {
        bytes.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
    }
    return bytes;
}

std::uint32_t number(const Bytes& bytes) {
    std::uint32_t value = 0;
    for (std::size_t i = bytes.size(); i > 0; --i) {
        value = (value << 8U) | bytes[i - 1];
    }
    return value;
}

}  // namespace

Bytes numbered_frame(std::size_t size, std::uint8_t index) {
    Bytes frame = from_hex("02 4e 49 43 00 01 02 00 00 00 00");
    frame.push_back(index);
    frame.push_back(0x88);
    frame.push_back(0xB5);
    while (frame.size() < size) {
        frame.push_back(static_cast<std::uint8_t>(frame.size()));
    }
    frame.resize(size);
    return frame;
}

Bytes with_header(const Bytes& frame) { return joined({zeros(12), frame}); }

Bytes received(const Bytes& frame) {
    return joined({from_hex("00 00 00 00 00 00 00 00 00 00 01 00"), frame});
}

GuestMemory::GuestMemory(std::uint16_t ring_size)
    : GuestMemory{ring_size, {{.address = 0, .size = kBytes}}} {}

GuestMemory::GuestMemory(std::uint16_t ring_size, const std::vector<Range>& regions)
    : ring_size_{ring_size} {
    for (const Range& range : regions) {
        regions_.push_back({.address = range.address, .bytes = std::vector<std::byte>(range.size)});
    }
}

std::vector<nic::GuestRegion> GuestMemory::regions() {
    std::vector<nic::GuestRegion> regions;
    regions.reserve(regions_.size());
    for (Region& region : regions_) {
        regions.push_back({.address = region.address, .bytes = region.bytes});
    }
    return regions;
}

nic::RingSetup GuestMemory::ring(std::uint32_t queue, std::uint16_t base) const {
    return {.descriptors = descriptor_table(queue),
            .available = available_ring(queue),
            .used = used_ring(queue),
            .size = ring_size_,
            .base = base};
}

std::span<const std::byte> GuestMemory::at(std::uint64_t address, std::size_t size) const {
    for (const Region& region : regions_) {
        if (address >= region.address && address - region.address + size <= region.bytes.size()) {
            return std::span{region.bytes}.subspan(address - region.address, size);
        }
    }
    throw std::out_of_range{"a range of guest memory that the test does not have"};
}

std::span<std::byte> GuestMemory::at(std::uint64_t address, std::size_t size) {
    for (Region& region : regions_) {
        if (address >= region.address && address - region.address + size <= region.bytes.size()) {
            return std::span{region.bytes}.subspan(address - region.address, size);
        }
    }
    throw std::out_of_range{"a range of guest memory that the test does not have"};
}

void GuestMemory::write(std::uint64_t address, const Bytes& bytes) {
    std::ranges::copy(std::as_bytes(std::span{bytes}), at(address, bytes.size()).begin());
}

Bytes GuestMemory::read(std::uint64_t address, std::size_t size) const {
    Bytes bytes;
    for (const std::byte byte : at(address, size)) {
        bytes.push_back(std::to_integer<std::uint8_t>(byte));
    }
    return bytes;
}

void GuestMemory::write16(std::uint64_t address, std::uint16_t value) {
    write(address, little_endian(value, 2));
}

std::uint16_t GuestMemory::read16(std::uint64_t address) const {
    return static_cast<std::uint16_t>(number(read(address, 2)));
}

void GuestMemory::describe(std::uint32_t queue, std::uint16_t index, const Descriptor& descriptor) {
    write(descriptor_table(queue) + (std::uint64_t{16} * index),
          joined({little_endian(descriptor.address, 8), little_endian(descriptor.length, 4),
                  little_endian(descriptor.flags, 2), little_endian(descriptor.next, 2)}));
}

void GuestMemory::link(std::uint32_t queue, std::uint16_t head, std::vector<Descriptor> chain) {
    for (std::size_t i = 0; i < chain.size(); ++i) {
        const auto index = static_cast<std::uint16_t>(head + i);
        if (i + 1 < chain.size()) {
            chain[i].flags |= kNext;
            chain[i].next = static_cast<std::uint16_t>(index + 1);
        }
        describe(queue, index, chain[i]);
    }
}

void GuestMemory::put(std::uint32_t queue, std::uint16_t index, std::uint16_t head) {
    write16(available_ring(queue) + 4 + (std::uint64_t{2} * (index % ring_size_)), head);
}

void GuestMemory::set_available(std::uint32_t queue, std::uint16_t index) {
    write16(available_ring(queue) + 2, index);
}

void GuestMemory::set_flags(std::uint32_t queue, std::uint16_t flags) {
    write16(available_ring(queue), flags);
}

void GuestMemory::set_used(std::uint32_t queue, std::uint16_t index) {
    write16(used_ring(queue) + 2, index);
}

std::uint16_t GuestMemory::available(std::uint32_t queue) const {
    return read16(available_ring(queue) + 2);
}

std::uint16_t GuestMemory::used(std::uint32_t queue) const { return read16(used_ring(queue) + 2); }

std::uint16_t GuestMemory::used_flags(std::uint32_t queue) const {
    return read16(used_ring(queue));
}

GuestMemory::Element GuestMemory::element(std::uint32_t queue, std::uint16_t index) const {
    const std::uint64_t address = used_ring(queue) + 4 + (std::uint64_t{8} * (index % ring_size_));
    return {.head = number(read(address, 4)), .length = number(read(address + 4, 4))};
}

void GuestMemory::offer(std::uint32_t queue, std::uint16_t head, std::vector<Descriptor> chain) {
    link(queue, head, std::move(chain));
    const std::uint16_t index = available(queue);
    put(queue, index, head);
    set_available(queue, static_cast<std::uint16_t>(index + 1));
}

void GuestMemory::offer_receive(std::uint32_t queue, std::uint16_t head, std::uint32_t length) {
    write(buffer(queue, head), Bytes(kReceiveBytes, 0xFF));
    offer(queue, head,
          {{.address = buffer(queue, head), .length = length, .flags = kWritable, .next = 0}});
}

void GuestMemory::offer_transmit(std::uint32_t queue, std::uint16_t head, const Bytes& frame) {
    const Bytes bytes = with_header(frame);
    write(buffer(queue, head), bytes);
    offer(queue, head,
          {{.address = buffer(queue, head),
            .length = static_cast<std::uint32_t>(bytes.size()),
            .flags = 0,
            .next = 0}});
}

void GuestMemory::offer_command(std::uint32_t queue, std::uint16_t head, const Bytes& command) {
    const std::uint64_t address = buffer(queue, head);
    const auto length = static_cast<std::uint32_t>(command.size());
    write(address, joined({command, {0xFF}}));
    offer(queue, head,
          {{.address = address, .length = length, .flags = 0, .next = 0},
           {.address = address + length, .length = 1, .flags = kWritable, .next = 0}});
}

}  // namespace directed
