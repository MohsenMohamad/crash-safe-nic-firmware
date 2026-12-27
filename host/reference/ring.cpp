#include "host/reference/ring.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace nic::reference {
namespace {

/// Tokens of one byte: 8 bits in millionths.
constexpr std::uint64_t kByte = 8'000'000;

// Flags of a descriptor
constexpr std::uint16_t kNext = 1;
constexpr std::uint16_t kWrite = 2;
constexpr std::uint16_t kIndirect = 4;

struct Descriptor {
    std::uint64_t address = 0;
    std::uint32_t length = 0;
    std::uint16_t flags = 0;
    std::uint16_t next = 0;

    [[nodiscard]] bool has(std::uint16_t flag) const { return (flags & flag) != 0; }
};

Descriptor load(const Memory& memory, const Rings& rings, std::uint16_t index) {
    const std::uint64_t address = rings.descriptors + (std::uint64_t{16} * index);
    return {.address = memory.load64(address),
            .length = memory.load32(address + 8),
            .flags = memory.load16(address + 12),
            .next = memory.load16(address + 14)};
}

/// The lowest cause code of a descriptor.
Cause cause_of(const Descriptor& descriptor, const Memory& memory, const Rings& rings,
               bool behind_writable) {
    if (descriptor.has(kNext) && descriptor.next >= rings.size) {
        return Cause::index;
    }
    if (descriptor.length != 0 && !memory.find(descriptor.address, descriptor.length)) {
        return Cause::address;
    }
    if (descriptor.has(kIndirect)) {
        return Cause::indirect;
    }
    return behind_writable && !descriptor.has(kWrite) ? Cause::order : Cause::none;
}

/// RNG-16.
bool large_enough(const Chain& chain, Direction direction) {
    switch (direction) {
        case Direction::receive:
            return chain.writable_bytes() >= 1;
        case Direction::transmit:
            return chain.readable_bytes() >= kHeaderBytes;
        case Direction::control:
            return chain.readable_bytes() >= 2 && chain.writable_bytes() >= 1;
    }
    std::unreachable();
}

std::uint64_t sum(const std::vector<Buffer>& buffers) {
    std::uint64_t bytes = 0;
    for (const Buffer& buffer : buffers) {
        bytes += buffer.length;
    }
    return bytes;
}

constexpr std::uint64_t divide_up(std::uint64_t value, std::uint64_t by) {
    return (value / by) + (value % by == 0 ? 0 : 1);
}

}  // namespace

std::optional<std::span<const std::byte>> Memory::find(std::uint64_t address,
                                                       std::uint64_t size) const {
    for (const Region& region : regions_) {
        // Differences do not wrap where a sum could.
        if (address >= region.address && size <= region.bytes.size() &&
            address - region.address <= region.bytes.size() - size) {
            return region.bytes.subspan(address - region.address, size);
        }
    }
    return std::nullopt;
}

std::uint64_t Memory::load(std::uint64_t address, std::uint32_t size) const {
    std::uint64_t value = 0;
    if (const auto bytes = find(address, size)) {
        for (std::uint32_t i = 0; i < size; ++i) {
            value |= std::to_integer<std::uint64_t>((*bytes)[i]) << (8 * i);
        }
    }
    return value;
}

std::uint16_t Memory::load16(std::uint64_t address) const {
    return static_cast<std::uint16_t>(load(address, 2));
}

std::uint32_t Memory::load32(std::uint64_t address) const {
    return static_cast<std::uint32_t>(load(address, 4));
}

std::uint64_t Memory::load64(std::uint64_t address) const { return load(address, 8); }

Direction direction_of(std::uint32_t queue, std::uint32_t pairs) {
    if (queue == 2 * pairs) {
        return Direction::control;
    }
    return queue % 2 == 0 ? Direction::receive : Direction::transmit;
}

std::uint64_t Chain::readable_bytes() const { return sum(readable); }

std::uint64_t Chain::writable_bytes() const { return sum(writable); }

std::string_view rule_of(Cause cause) {
    static constexpr std::array<std::string_view, 8> kRules = {
        "RNG-01", "RNG-10", "RNG-11", "RNG-12", "RNG-13", "RNG-14", "RNG-15", "RNG-16"};
    return kRules.at(std::to_underlying(cause));
}

Look look_at(const Memory& memory, const Rings& rings, Direction direction, std::uint16_t next) {
    const auto bad = [](Cause cause) { return Look{.cause = cause, .chain = {}}; };
    const auto waiting = static_cast<std::uint16_t>(memory.load16(rings.available + 2) - next);
    if (waiting == 0) {
        return {};
    }
    if (waiting > rings.size) {
        return bad(Cause::pending_count);
    }
    std::uint16_t index =
        memory.load16(rings.available + 4 + (std::uint64_t{2} * rings.slot(next)));
    if (index >= rings.size) {
        return bad(Cause::index);
    }
    Chain chain{.head = index, .readable = {}, .writable = {}};
    for (std::uint32_t count = 1;; ++count) {
        if (count > rings.size) {
            return bad(Cause::chain_length);
        }
        const Descriptor descriptor = load(memory, rings, index);
        const Cause cause = cause_of(descriptor, memory, rings, !chain.writable.empty());
        if (cause != Cause::none) {
            return bad(cause);
        }
        (descriptor.has(kWrite) ? chain.writable : chain.readable)
            .push_back({.address = descriptor.address, .length = descriptor.length});
        if (!descriptor.has(kNext)) {
            break;
        }
        index = descriptor.next;
    }
    if (!large_enough(chain, direction)) {
        return bad(Cause::size);
    }
    return {.cause = Cause::none, .chain = std::move(chain)};
}

std::vector<std::uint8_t> gather(const Memory& memory, const Chain& chain, std::uint64_t offset,
                                 std::uint64_t size) {
    std::vector<std::uint8_t> bytes;
    for (const Buffer& buffer : chain.readable) {
        const std::uint64_t skipped = std::min<std::uint64_t>(offset, buffer.length);
        offset -= skipped;
        const std::uint64_t taken =
            std::min<std::uint64_t>(size - bytes.size(), buffer.length - skipped);
        if (taken == 0) {
            continue;
        }
        if (const auto found = memory.find(buffer.address + skipped, taken)) {
            for (const std::byte byte : *found) {
                bytes.push_back(std::to_integer<std::uint8_t>(byte));
            }
        }
    }
    return bytes;
}

std::vector<std::uint8_t> received_bytes(std::span<const std::uint8_t> frame) {
    // flags, gso_type and four fields of 0, then num_buffers 1.
    std::vector<std::uint8_t> bytes(kHeaderBytes, 0);
    bytes.at(10) = 1;
    bytes.insert(bytes.end(), frame.begin(), frame.end());
    return bytes;
}

End end_of_receive(const Chain& chain, std::uint64_t frame_bytes) {
    return chain.writable_bytes() < kHeaderBytes + frame_bytes ? End::buffer_size : End::delivered;
}

End end_of_transmit(const Chain& chain, bool link_up) {
    const std::uint64_t length = transmit_length(chain);
    if (length < kShortestFrame || length > kLongestFrame) {
        return End::tx_length;
    }
    return link_up ? End::sent : End::tx_link;
}

std::uint64_t transmit_length(const Chain& chain) { return chain.readable_bytes() - kHeaderBytes; }

std::uint32_t used_length(End end, std::uint64_t frame_bytes) {
    switch (end) {
        case End::delivered:
            return static_cast<std::uint32_t>(kHeaderBytes + frame_bytes);
        case End::completed:
            return 1;
        default:
            return 0;
    }
}

std::string_view name(Counter counter) {
    static constexpr std::array<std::string_view, kCounters> kNames = {
        "RX received",    "RX delivered", "RX LENGTH",     "RX LINK",
        "RX MODE",        "RX VLAN",      "RX QUEUE",      "RX NO_BUFFER",
        "RX BUFFER_SIZE", "RX DISCARD",   "RX RING_ERROR", "TX fetched",
        "TX sent",        "TX_LENGTH",    "TX_LINK",       "TX_DISCARD"};
    return kNames.at(std::to_underlying(counter));
}

void Counters::end(std::uint32_t queue, End end, std::uint64_t frame_bytes) {
    switch (end) {
        case End::delivered:
            add(Counter::rx_delivered);
            break;
        case End::sent:
            add(Counter::tx_sent);
            break;
        case End::tx_link:
            add(Counter::tx_link);
            break;
        case End::buffer_size:
            add(Counter::rx_buffer_size);
            return;
        case End::tx_length:
            add(Counter::tx_length);
            return;
        case End::completed:
            return;
    }
    bytes_.at(queue) += static_cast<std::uint32_t>(frame_bytes);
}

std::uint64_t Bucket::room() const { return kByte * depth_; }

std::uint64_t Bucket::tokens(std::uint64_t now_ns) const {
    const std::uint64_t missing = room() - tokens_;
    const std::uint64_t time = now_ns - since_ns_;
    // A product could wrap. The time until the bucket is full cannot.
    if (rate_ != 0 && time >= divide_up(missing, rate_)) {
        return room();
    }
    return tokens_ + (rate_ * time);
}

void Bucket::settle(std::uint64_t now_ns) {
    tokens_ = tokens(now_ns);
    since_ns_ = now_ns;
}

void Bucket::fill(std::uint64_t now_ns) {
    tokens_ = room();
    since_ns_ = now_ns;
}

void Bucket::set_rate(std::uint64_t now_ns, std::uint32_t kbit) {
    settle(now_ns);
    rate_ = kbit;
}

void Bucket::set_depth(std::uint64_t now_ns, std::uint32_t bytes) {
    settle(now_ns);
    depth_ = bytes;
    tokens_ = std::min(tokens_, room());
}

void Bucket::take(std::uint64_t now_ns, std::uint64_t bytes) {
    settle(now_ns);
    tokens_ -= std::min(tokens_, kByte * bytes);
}

bool Bucket::passes(std::uint64_t now_ns, std::uint64_t bytes) const {
    return tokens(now_ns) >= kByte * bytes;
}

std::optional<std::uint64_t> Bucket::passes_at(std::uint64_t now_ns, std::uint64_t bytes) const {
    if (passes(now_ns, bytes)) {
        return now_ns;
    }
    if (rate_ == 0 || bytes > depth_) {
        return std::nullopt;
    }
    return now_ns + divide_up((kByte * bytes) - tokens(now_ns), rate_);
}

std::uint64_t wire_ns(std::uint64_t frame_bytes, std::uint32_t rate_kbit) {
    return divide_up(kByte * frame_bytes, rate_kbit);
}

std::uint32_t next_on_the_wire(std::uint32_t ready, std::optional<std::uint32_t> last) {
    const std::uint32_t behind = last ? ready & ~((2U << *last) - 1) : ready;
    return static_cast<std::uint32_t>(std::countr_zero(behind != 0 ? behind : ready));
}

}  // namespace nic::reference
