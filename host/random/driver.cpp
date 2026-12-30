#include "host/random/driver.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <ranges>
#include <utility>
#include <vector>

#include "host/checks/limits.hpp"
#include "host/checks/spec.hpp"
#include "host/random/operation.hpp"
#include "host/random/random.hpp"
#include "host/reference/ring.hpp"
#include "interface/observation.hpp"
#include "interface/testbench.hpp"

namespace nic::random {
namespace {

using reference::Cause;
using reference::Direction;

// Flags of a descriptor.
constexpr std::uint16_t kNext = 1;
constexpr std::uint16_t kWrite = 2;
constexpr std::uint16_t kIndirect = 4;

constexpr std::uint64_t kFirstAddress = 0x1'0000'0000;
// One page for the descriptors of a queue, and one for its two rings.
constexpr std::size_t kPage = 4'096;
constexpr std::size_t kRingBytes = 2 * kPage;
constexpr std::size_t kAvailable = kPage;
constexpr std::size_t kUsed = kPage + 1'024;
constexpr std::size_t kDescriptorBytes = 16;
constexpr std::size_t kBuffers = 1;

/// Differs from byte to byte and from buffer to buffer, so that a shifted copy shows.
std::byte pattern(std::size_t offset) {
    return static_cast<std::byte>((offset * 37) + (offset / kBufferBytes) + 1);
}

/// What the device may write holds something else than what it reads.
constexpr std::size_t kUnwritten = 0x5A;

}  // namespace

Driver::Driver(const checks::spec::Numbers& numbers, const RingPlan& plan)
    : numbers_{numbers}, plan_{plan}, queues_(numbers.queues()) {
    memory_.at(kBuffers).resize(std::size_t{numbers.queues()} * plan.entries * kBufferBytes);
}

std::vector<GuestRegion> Driver::new_rings() {
    // The bytes of a vector stay where they are when it moves.
    old_rings_.push_back(std::exchange(
        memory_.at(0), std::vector<std::byte>(std::size_t{numbers_.queues()} * kRingBytes)));
    return {{.address = kFirstAddress, .bytes = memory_.at(0)},
            {.address = kFirstAddress + memory_.at(0).size(), .bytes = memory_.at(kBuffers)}};
}

RingSetup Driver::start(std::uint32_t queue) {
    Queue& at = queues_.at(queue);
    const auto base = static_cast<std::uint16_t>(plan_.base);
    at = {.offered = base, .used = base, .free = {}, .out = {}, .damage = {}};
    at.out.resize(plan_.entries);
    // The lowest one is the next.
    for (std::uint32_t left = plan_.entries; left > 0; --left) {
        at.free.push_back(static_cast<std::uint16_t>(left - 1));
    }
    store(rings_of(queue, kAvailable + 2), base, 2);
    store(rings_of(queue, kUsed + 2), base, 2);
    const std::uint64_t address = kFirstAddress + (queue * kRingBytes);
    return {.descriptors = address,
            .available = address + kAvailable,
            .used = address + kUsed,
            .size = static_cast<std::uint16_t>(plan_.entries),
            .base = base};
}

std::uint64_t Driver::load(Place place, std::size_t size) const {
    std::uint64_t value = 0;
    for (std::size_t i = size; i > 0; --i) {
        value = (value << 8U) |
                std::to_integer<std::uint64_t>(memory_.at(place.region).at(place.offset + i - 1));
    }
    return value;
}

void Driver::store(Place place, std::uint64_t value, std::size_t size) {
    for (std::size_t i = 0; i < size; ++i) {
        memory_.at(place.region).at(place.offset + i) = static_cast<std::byte>(value >> (8 * i));
    }
}

void Driver::spoil(std::uint32_t queue, Place place, std::uint64_t value, std::size_t size) {
    queues_.at(queue).damage.push_back({.place = place, .value = load(place, size), .size = size});
    store(place, value, size);
}

Driver::Place Driver::rings_of(std::uint32_t queue, std::size_t offset) {
    return {.region = 0, .offset = (queue * kRingBytes) + offset};
}

Driver::Place Driver::descriptor(std::uint32_t queue, std::uint16_t index) {
    return rings_of(queue, kDescriptorBytes * index);
}

Driver::Place Driver::buffer(std::uint32_t queue, std::uint16_t descriptor) const {
    return {.region = kBuffers,
            .offset = ((std::size_t{queue} * plan_.entries) + descriptor) * kBufferBytes};
}

std::uint64_t Driver::buffer_address(std::uint32_t queue, std::uint16_t descriptor) const {
    return kFirstAddress + memory_.at(0).size() + buffer(queue, descriptor).offset;
}

std::uint16_t Driver::slot(std::uint16_t index) const {
    return static_cast<std::uint16_t>(index % plan_.entries);
}

/// Takes back what the used ring shows. A wrong device may show anything, and the checks
/// have seen it by then. What is not out stays as it is.
void Driver::collect(std::uint32_t queue) {
    Queue& at = queues_.at(queue);
    const auto shown = static_cast<std::uint16_t>(load(rings_of(queue, kUsed + 2), 2));
    std::uint32_t left = static_cast<std::uint16_t>(shown - at.used);
    for (left = std::min(left, plan_.entries); left > 0; --left) {
        const std::uint64_t head =
            load(rings_of(queue, kUsed + 4 + (std::size_t{8} * slot(at.used))), 4);
        ++at.used;
        if (head < at.out.size()) {
            for (const std::uint16_t back : std::exchange(at.out[head], {})) {
                at.free.push_back(back);
            }
        }
    }
}

void Driver::write(std::uint32_t queue, std::uint16_t index, const Descriptor& value) {
    const Place place = descriptor(queue, index);
    const auto field = [&](std::size_t offset, std::uint64_t part, std::size_t size) {
        store({.region = place.region, .offset = place.offset + offset}, part, size);
    };
    field(0, value.address, 8);
    field(8, value.length, 4);
    field(12, value.flags, 2);
    field(14, value.next, 2);
}

bool is_legal(const OfferChains& chains, const checks::spec::Numbers& numbers) {
    const auto bytes = [&](bool writable) {
        std::uint64_t sum = 0;
        for (const Piece& piece : chains.pieces) {
            sum += piece.writable == writable ? piece.size : 0;
        }
        return sum;
    };
    if (chains.queue >= numbers.queues() || chains.pieces.empty() ||
        chains.pieces.size() > kMostPieces || chains.cause > kLastCause ||
        chains.bytes.size() > bytes(false) ||
        !std::ranges::is_sorted(chains.pieces, {}, &Piece::writable) ||
        std::ranges::max(chains.pieces, {}, &Piece::size).size > kBufferBytes) {
        return false;
    }
    switch (reference::direction_of(chains.queue, numbers.pairs)) {
        case Direction::receive:
            return bytes(true) >= 1;
        case Direction::transmit:
            return bytes(false) >= reference::kHeaderBytes;
        case Direction::control:
            return bytes(false) >= 2 && bytes(true) >= 1;
    }
    std::unreachable();
}

bool Driver::offer(const OfferChains& chains) {
    collect(chains.queue);
    bool any = false;
    for (std::uint32_t left = chains.copies; left > 0; --left) {
        if (is_damaged(chains.queue) || !offer_one(chains, left == 1 ? chains.cause : 0)) {
            return any;
        }
        any = true;
    }
    return any;
}

/// Writes the whole chain, then its place in the ring, then the available index.
bool Driver::offer_one(const OfferChains& chains, std::uint32_t cause) {
    Queue& at = queues_.at(chains.queue);
    // This damage needs a readable descriptor behind a writable one.
    const std::size_t more = cause == std::to_underlying(Cause::order) ? 2 : 0;
    const std::size_t size = chains.pieces.size() + more;
    if (at.free.size() < size) {
        return false;
    }
    std::vector<std::uint16_t> chain{at.free.end() - static_cast<std::ptrdiff_t>(size),
                                     at.free.end()};
    std::ranges::reverse(chain);
    at.free.resize(at.free.size() - size);
    fill(chains.queue, chain, chains);
    store(rings_of(chains.queue, kAvailable + 4 + (std::size_t{2} * slot(at.offered))),
          chain.front(), 2);
    ++at.offered;
    if (cause != 0) {
        damage(chains, chain);
    }
    // The damage may have an index of its own.
    const std::uint32_t beyond = cause == std::to_underlying(Cause::pending_count)
                                     ? plan_.entries + (chains.variant % 1'000)
                                     : 0;
    const Place index = rings_of(chains.queue, kAvailable + 2);
    store(index, at.offered, 2);
    if (beyond != 0) {
        spoil(chains.queue, index, static_cast<std::uint16_t>(at.offered + beyond), 2);
    }
    at.out.at(chain.front()) = std::move(chain);
    return true;
}

void Driver::fill(std::uint32_t queue, const std::vector<std::uint16_t>& chain,
                  const OfferChains& chains) {
    std::size_t given = 0;
    for (std::size_t i = 0; i < chains.pieces.size(); ++i) {
        const Piece& piece = chains.pieces[i];
        const bool last = i + 1 == chains.pieces.size();
        write(queue, chain[i],
              {.address = buffer_address(queue, chain[i]),
               .length = piece.size,
               .flags =
                   static_cast<std::uint16_t>((piece.writable ? kWrite : 0U) | (last ? 0U : kNext)),
               .next = last ? std::uint16_t{0} : chain[i + 1]});
        const Place place = buffer(queue, chain[i]);
        const auto bytes = std::span{memory_.at(place.region)}.subspan(place.offset, piece.size);
        for (std::size_t byte = 0; byte < bytes.size(); ++byte) {
            if (!piece.writable && given < chains.bytes.size()) {
                bytes[byte] = static_cast<std::byte>(chains.bytes[given++]);
            } else {
                bytes[byte] = pattern(place.offset + byte + (piece.writable ? kUnwritten : 0));
            }
        }
    }
}

/// Exactly one fault, of the wanted cause. The rest of the chain stays legal, so no other
/// rule can be the first one.
void Driver::damage(const OfferChains& chains, const std::vector<std::uint16_t>& chain) {
    const std::uint16_t chosen = chain[chains.variant / 4 % chains.pieces.size()];
    const Place flags{.region = 0, .offset = descriptor(chains.queue, chosen).offset + 12};
    switch (static_cast<Cause>(chains.cause)) {
        case Cause::index:
        case Cause::chain_length:
            damage_next(chains, chain);
            break;
        case Cause::address:
            damage_buffer(chains, chain);
            break;
        case Cause::indirect:
            spoil(chains.queue, flags, load(flags, 2) | kIndirect, 2);
            break;
        case Cause::order: {
            // The chain goes on with a writable descriptor and a readable one behind it.
            const std::size_t end = chains.pieces.size();
            const std::uint16_t before = chain[end - 1];
            write(chains.queue, chain[end],
                  {.address = buffer_address(chains.queue, chain[end]),
                   .length = 1,
                   .flags = kNext | kWrite,
                   .next = chain[end + 1]});
            write(chains.queue, chain[end + 1],
                  {.address = buffer_address(chains.queue, chain[end + 1]), .length = 1});
            const std::size_t link = descriptor(chains.queue, before).offset;
            spoil(chains.queue, {.region = 0, .offset = link + 14}, chain[end], 2);
            const Place last{.region = 0, .offset = link + 12};
            spoil(chains.queue, last, load(last, 2) | kNext, 2);
            break;
        }
        case Cause::size:
            damage_sizes(chains, chain);
            break;
        default:
            break;
    }
}

/// An index outside of the ring, or a chain without an end.
void Driver::damage_next(const OfferChains& chains, const std::vector<std::uint16_t>& chain) {
    const std::uint32_t queue = chains.queue;
    const auto link = [&](std::uint16_t from, std::uint32_t to) {
        const std::size_t offset = descriptor(queue, from).offset;
        spoil(queue, {.region = 0, .offset = offset + 14}, to, 2);
        const Place flags{.region = 0, .offset = offset + 12};
        spoil(queue, flags, load(flags, 2) | kNext, 2);
    };
    if (static_cast<Cause>(chains.cause) == Cause::chain_length) {
        // Back to the first one with the direction of the last, so that the order is right.
        const auto first =
            std::ranges::find(chains.pieces, chains.pieces.back().writable, &Piece::writable);
        const auto target = chains.variant % 2 == 0
                                ? static_cast<std::size_t>(first - chains.pieces.begin())
                                : chains.pieces.size() - 1;
        link(chain[chains.pieces.size() - 1], chain[target]);
        return;
    }
    const std::uint32_t outside = chains.variant % 2 == 0 ? plan_.entries : 0xFFFFU;
    if (chains.variant / 2 % 2 == 0) {
        const auto place = static_cast<std::uint16_t>(queues_.at(queue).offered - 1);
        spoil(queue, rings_of(queue, kAvailable + 4 + (std::size_t{2} * slot(place))), outside, 2);
    } else {
        link(chain[chains.variant / 4 % chains.pieces.size()], outside);
    }
}

/// A buffer that is not inside of one region.
void Driver::damage_buffer(const OfferChains& chains, const std::vector<std::uint16_t>& chain) {
    const std::uint16_t chosen = chain[chains.variant / 4 % chains.pieces.size()];
    const std::size_t offset = descriptor(chains.queue, chosen).offset;
    const Place size{.region = 0, .offset = offset + 8};
    // An empty one has no fault, and one byte cannot lie in two regions.
    const std::uint64_t length = std::max<std::uint64_t>(load(size, 4), 2);
    const std::uint64_t between = kFirstAddress + memory_.at(0).size();
    const std::uint64_t end = between + memory_.at(kBuffers).size();
    const std::array<std::uint64_t, 4> addresses = {
        between - 1,                                             // Across two regions that touch.
        end - length + 1,                                        // The last byte is outside.
        std::numeric_limits<std::uint64_t>::max() - length + 2,  // Wraps to 0.
        0};
    spoil(chains.queue, size, length, 4);
    spoil(chains.queue, {.region = 0, .offset = offset}, addresses.at(chains.variant % 4), 8);
}

/// Too few bytes: one below the limit of RNG-16, or fewer.
void Driver::damage_sizes(const OfferChains& chains, const std::vector<std::uint16_t>& chain) {
    const Direction direction = reference::direction_of(chains.queue, numbers_.pairs);
    // The control queue needs bytes of both directions. One of the two is missing.
    const bool writable = direction == Direction::receive ||
                          (direction == Direction::control && chains.variant % 2 == 0);
    std::uint32_t left = 0;
    if (!writable) {
        left =
            direction == Direction::control ? chains.variant / 2 % 2 : 11 - (chains.variant % 12);
    }
    for (std::size_t i = 0; i < chains.pieces.size(); ++i) {
        if (chains.pieces[i].writable == writable) {
            const Place size{.region = 0, .offset = descriptor(chains.queue, chain[i]).offset + 8};
            spoil(chains.queue, size, std::exchange(left, 0), 4);
        }
    }
}

void Driver::set_quiet(std::uint32_t queue, bool on) {
    store(rings_of(queue, kAvailable), on ? 1 : 0, 2);
}

void Driver::repair(std::uint32_t queue) {
    for (const Undo& undo : std::exchange(queues_.at(queue).damage, {}) | std::views::reverse) {
        store(undo.place, undo.value, undo.size);
    }
}

void Latencies::observe(const Observation& entry) {
    const Name name{entry.guest, static_cast<DmaStep>(entry.value & ~NO_EFFECT)};
    if (entry.kind == Observed::dma_begin) {
        under_way_.push_back(name);
    } else if (entry.kind == Observed::dma_end) {
        std::erase(under_way_, name);
        if (stuck_ == name) {
            stuck_.reset();
        }
    }
}

bool Latencies::is_under_way(const Name& name) const {
    return std::ranges::contains(under_way_, name);
}

std::uint64_t Latencies::latency_ns(std::uint32_t /*queue*/, std::uint64_t chain,
                                    DmaStep step) noexcept {
    const Name name{chain, step};
    if (!stuck_ && std::ranges::contains(to_stick_, name)) {
        stuck_ = name;
        return STUCK;
    }
    if (seed_ == 0) {
        return DEFAULT_NS;
    }
    // Its own sequence for each operation. The shortest and the longest come often.
    Random random{(std::uint64_t{seed_} << 32U) ^ (chain * 4) ^ std::to_underlying(step)};
    const std::uint64_t longest = checks::longest_dma_ns(profile_);
    const std::uint64_t kind = random.below(8);
    if (kind < 2) {
        return kind == 0 ? DEFAULT_NS : longest;
    }
    return random.between(DEFAULT_NS, longest);
}

}  // namespace nic::random
