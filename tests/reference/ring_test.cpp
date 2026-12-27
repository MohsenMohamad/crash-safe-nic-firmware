#include "host/reference/ring.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ostream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "tests/directed/rings.hpp"
#include "tests/directed/traffic.hpp"

// The rings, times and counters of docs/verification/stage-3.md, with the results written
// there.
namespace {

using directed::Bytes;
using directed::Descriptor;
using directed::GuestMemory;
using directed::kIndirect;
using directed::kNext;
using directed::kWritable;
using directed::numbered_frame;
using nic::reference::Bucket;
using nic::reference::Cause;
using nic::reference::Chain;
using nic::reference::Counter;
using nic::reference::Direction;
using nic::reference::End;
using nic::reference::Look;
using nic::reference::Memory;

constexpr std::uint32_t kReceiveQueue = 0;
constexpr std::uint32_t kTransmitQueue = 1;
constexpr std::uint32_t kControlQueue = 8;

Memory shown(GuestMemory& guest) {
    std::vector<nic::reference::Region> regions;
    for (const auto& region : guest.regions()) {
        regions.push_back({.address = region.address, .bytes = region.bytes});
    }
    return Memory{std::move(regions)};
}

Look look(GuestMemory& guest, std::uint32_t queue, std::uint16_t next = 0) {
    const nic::RingSetup ring = guest.ring(queue);
    return look_at(shown(guest),
                   {.descriptors = ring.descriptors,
                    .available = ring.available,
                    .used = ring.used,
                    .size = ring.size},
                   nic::reference::direction_of(queue, 4), next);
}

std::uint32_t crc32(const Bytes& bytes) {
    std::uint32_t crc = 0xFFFFFFFF;
    for (const std::uint8_t byte : bytes) {
        crc ^= byte;
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1U) ^ ((crc & 1U) != 0 ? 0xEDB88320U : 0U);
        }
    }
    return ~crc;
}

TEST(Frame, HasTheBytesOfThePage) {
    EXPECT_EQ(crc32(numbered_frame(13, 0)), 0xD6A4164BU);
    EXPECT_EQ(crc32(numbered_frame(14, 0)), 0x88D19480U);
    EXPECT_EQ(crc32(numbered_frame(60, 0)), 0x1F6601F4U);
    EXPECT_EQ(crc32(numbered_frame(64, 0)), 0xF6C0F295U);
    EXPECT_EQ(crc32(numbered_frame(1'518, 0)), 0x210B01B2U);
    EXPECT_EQ(crc32(numbered_frame(1'519, 0)), 0xB0FEF953U);
    EXPECT_EQ(crc32(numbered_frame(5'000, 0)), 0xAFB9457CU);
}

/// A chain in slot 0 of an empty ring, and what the queue finds.
struct RingCase {
    std::string_view name;
    std::uint32_t queue;
    std::vector<Descriptor> descriptors;  ///< From descriptor 0 on, as they are.
    Cause cause = Cause::none;
    std::uint16_t head = 0;
    std::uint16_t available = 1;

    friend void PrintTo(const RingCase& each, std::ostream* out) { *out << each.name; }
};

Descriptor readable(std::uint32_t length, std::uint16_t flags = 0, std::uint16_t next = 0) {
    return {.address = 0x10000, .length = length, .flags = flags, .next = next};
}

Descriptor writable(std::uint32_t length, std::uint16_t flags = 0, std::uint16_t next = 0) {
    return readable(length, flags | kWritable, next);
}

std::vector<Descriptor> full_ring(std::uint16_t last_flags) {
    std::vector<Descriptor> chain;
    chain.reserve(256);
    for (std::uint16_t i = 0; i < 256; ++i) {
        chain.push_back(readable(i < 26 ? 1 : 0, kNext, static_cast<std::uint16_t>(i + 1)));
    }
    chain.back() = readable(0, last_flags, 0);
    return chain;
}

std::vector<RingCase> ring_cases() {
    constexpr std::uint64_t kTop = 0xFFFFFFFFFFFFFFF0;
    return {
        {.name = "W-RNG-01", .queue = 1, .descriptors = {readable(26)}, .available = 256},
        {.name = "W-RNG-02",
         .queue = 1,
         .descriptors = {readable(26)},
         .cause = Cause::pending_count,
         .available = 257},
        {.name = "W-RNG-02, control",
         .queue = 8,
         .descriptors = {readable(4, kNext, 1), writable(1)},
         .cause = Cause::pending_count,
         .available = 257},
        {.name = "W-RNG-08, head",
         .queue = 1,
         .descriptors = {},
         .cause = Cause::index,
         .head = 256},
        {.name = "W-RNG-08, next",
         .queue = 1,
         .descriptors = {readable(26, kNext, 256)},
         .cause = Cause::index},
        {.name = "W-RNG-09",
         .queue = 1,
         .descriptors = {readable(13, kNext, 1), readable(13, kNext, 0)},
         .cause = Cause::chain_length},
        {.name = "W-RNG-09, neighbor", .queue = 1, .descriptors = full_ring(0)},
        {.name = "257 descriptors",
         .queue = 1,
         .descriptors = full_ring(kNext),
         .cause = Cause::chain_length},
        {.name = "W-RNG-11",
         .queue = 0,
         .descriptors = {{.address = kTop, .length = 32, .flags = kWritable, .next = 0}},
         .cause = Cause::address},
        {.name = "one byte behind the region",
         .queue = 1,
         .descriptors =
             {{.address = GuestMemory::kBytes - 26, .length = 27, .flags = 0, .next = 0}},
         .cause = Cause::address},
        {.name = "the last bytes of the region",
         .queue = 1,
         .descriptors =
             {{.address = GuestMemory::kBytes - 26, .length = 26, .flags = 0, .next = 0}}},
        {.name = "W-RNG-27",
         .queue = 1,
         .descriptors = {readable(12, kNext, 1),
                         {.address = ~std::uint64_t{0}, .length = 0, .flags = kNext, .next = 2},
                         readable(60)}},
        {.name = "W-RNG-27, one byte",
         .queue = 1,
         .descriptors = {readable(12, kNext, 1),
                         {.address = ~std::uint64_t{0}, .length = 1, .flags = kNext, .next = 2},
                         readable(60)},
         .cause = Cause::address},
        {.name = "W-RNG-13",
         .queue = 1,
         .descriptors = {readable(32, kIndirect)},
         .cause = Cause::indirect},
        {.name = "W-RNG-14",
         .queue = 1,
         .descriptors = {readable(26, kNext, 1), writable(1, kNext, 2), readable(1)},
         .cause = Cause::order},
        {.name = "W-RNG-14, neighbor",
         .queue = 1,
         .descriptors = {readable(26, kNext, 1), readable(1, kNext, 2), writable(1)}},
        {.name = "W-RNG-15", .queue = 1, .descriptors = {readable(11)}, .cause = Cause::size},
        {.name = "W-RNG-15, neighbor", .queue = 1, .descriptors = {readable(12)}},
        {.name = "W-RNG-16, one byte",
         .queue = 8,
         .descriptors = {readable(1, kNext, 1), writable(1)},
         .cause = Cause::size},
        {.name = "W-RNG-16, no status byte",
         .queue = 8,
         .descriptors = {readable(2)},
         .cause = Cause::size},
        {.name = "W-RNG-16, neighbor",
         .queue = 8,
         .descriptors = {readable(2, kNext, 1), writable(1)}},
        {.name = "W-RNG-17", .queue = 0, .descriptors = {writable(0)}, .cause = Cause::size},
        {.name = "W-RNG-17, neighbor", .queue = 0, .descriptors = {writable(1)}},
        {.name = "W-RNG-18a",
         .queue = 1,
         .descriptors = {readable(26, kIndirect | kNext, 1), readable(1, kNext, 256)},
         .cause = Cause::indirect},
        {.name = "W-RNG-18a, neighbor",
         .queue = 1,
         .descriptors = {readable(26, kNext, 1), readable(1, kNext, 256)},
         .cause = Cause::index},
        {.name = "W-RNG-18b",
         .queue = 1,
         .descriptors = {readable(26, kIndirect | kNext, 256)},
         .cause = Cause::index},
        {.name = "W-RNG-18c",
         .queue = 1,
         .descriptors = {readable(5, kNext, 1), readable(5, kNext, 2), readable(1, kIndirect)},
         .cause = Cause::indirect},
        {.name = "W-RNG-18d",
         .queue = 1,
         .descriptors = {},
         .cause = Cause::pending_count,
         .head = 256,
         .available = 257},
        {.name = "W-RNG-18e",
         .queue = 1,
         .descriptors = {{.address = kTop, .length = 16, .flags = kNext, .next = 256}},
         .cause = Cause::index},
        {.name = "W-RNG-18e, neighbor",
         .queue = 1,
         .descriptors = {{.address = kTop, .length = 16, .flags = kNext, .next = 1}, readable(26)},
         .cause = Cause::address},
        {.name = "address before order",
         .queue = 1,
         .descriptors = {writable(1, kNext, 1),
                         {.address = kTop, .length = 32, .flags = 0, .next = 0}},
         .cause = Cause::address},
        {.name = "indirect before order",
         .queue = 1,
         .descriptors = {writable(1, kNext, 1), readable(26, kIndirect)},
         .cause = Cause::indirect},
    };
}

class Validation : public testing::TestWithParam<RingCase> {};

TEST_P(Validation, GivesTheCause) {
    const RingCase& each = GetParam();
    GuestMemory guest;
    for (std::size_t i = 0; i < each.descriptors.size(); ++i) {
        guest.describe(each.queue, static_cast<std::uint16_t>(i), each.descriptors[i]);
    }
    guest.put(each.queue, 0, each.head);
    guest.set_available(each.queue, each.available);
    const Look found = look(guest, each.queue);
    EXPECT_EQ(found.cause, each.cause) << rule_of(found.cause);
    EXPECT_EQ(found.chain.has_value(), each.cause == Cause::none);
}

std::string letters_of(const testing::TestParamInfo<RingCase>& info) {
    std::string name{info.param.name};
    std::erase_if(name, [](char c) { return std::isalnum(static_cast<unsigned char>(c)) == 0; });
    return name;
}

INSTANTIATE_TEST_SUITE_P(Rings, Validation, testing::ValuesIn(ring_cases()), letters_of);

/// The codes of docs/spec/host-interface.md.
TEST(Ring, NumbersTheCauses) {
    EXPECT_EQ(static_cast<int>(Cause::pending_count), 1);
    EXPECT_EQ(static_cast<int>(Cause::index), 2);
    EXPECT_EQ(static_cast<int>(Cause::chain_length), 3);
    EXPECT_EQ(static_cast<int>(Cause::address), 4);
    EXPECT_EQ(static_cast<int>(Cause::indirect), 5);
    EXPECT_EQ(static_cast<int>(Cause::order), 6);
    EXPECT_EQ(static_cast<int>(Cause::size), 7);
    EXPECT_EQ(rule_of(Cause::pending_count), "RNG-10");
    EXPECT_EQ(rule_of(Cause::size), "RNG-16");
}

/// W-RNG-10: one region that ends at 0x0FFFFFFF. W-RNG-12: two regions that follow each
/// other.
TEST(Ring, KeepsABufferInOneRegion) {
    GuestMemory guest{256,
                      {{.address = 0, .size = 0x10000},
                       {.address = 0x10000, .size = 0x10000},
                       {.address = 0x100000, .size = 0x580000}}};
    const auto found = [&](std::uint64_t address, std::uint32_t length) {
        guest.set_available(kTransmitQueue, 0);
        guest.offer(kTransmitQueue, 0,
                    {readable(26), {.address = address, .length = length, .flags = 0, .next = 0}});
        return look(guest, kTransmitQueue).cause;
    };
    EXPECT_EQ(found(0xFFF0, 32), Cause::address);
    EXPECT_EQ(found(0xFFF0, 17), Cause::address);
    EXPECT_EQ(found(0xFFF0, 16), Cause::none);
    EXPECT_EQ(found(0x1FFF0, 17), Cause::address);
    EXPECT_EQ(found(0x20000, 1), Cause::address);
}

/// The index wraps, and an index that is behind the next one counts 65,535 chains.
TEST(Ring, CountsModulo65536) {
    GuestMemory guest;
    guest.offer_transmit(kTransmitQueue, 0, numbered_frame(14, 0));
    guest.put(kTransmitQueue, 65'535, 0);
    guest.set_available(kTransmitQueue, 255);
    EXPECT_EQ(look(guest, kTransmitQueue, 65'535).cause, Cause::none);
    guest.set_available(kTransmitQueue, 256);
    EXPECT_EQ(look(guest, kTransmitQueue, 65'535).cause, Cause::pending_count);
    guest.set_available(kTransmitQueue, 7);
    const Look empty = look(guest, kTransmitQueue, 7);
    EXPECT_EQ(empty.cause, Cause::none);
    EXPECT_FALSE(empty.chain);
    EXPECT_EQ(look(guest, kTransmitQueue, 8).cause, Cause::pending_count);
}

TEST(Ring, FindsTheHeadInTheSlotOfTheIndex) {
    GuestMemory guest;
    guest.link(kTransmitQueue, 9, {readable(26)});
    guest.put(kTransmitQueue, 65'530, 9);
    guest.set_available(kTransmitQueue, 65'531);
    const Look found = look(guest, kTransmitQueue, 65'530);
    EXPECT_EQ(found.chain.value_or(Chain{}).head, 9);
}

TEST(Ring, GathersAcrossDescriptors) {
    GuestMemory guest;
    guest.write(0x10000, directed::from_hex("00 01 02 03 04"));
    guest.write(0x20000, directed::from_hex("05 06 07"));
    const Chain chain{.head = 0,
                      .readable = {{.address = 0x10000, .length = 5},
                                   {.address = ~std::uint64_t{0}, .length = 0},
                                   {.address = 0x20000, .length = 3}},
                      .writable = {}};
    const Memory memory = shown(guest);
    EXPECT_EQ(gather(memory, chain, 0, 100), directed::from_hex("00 01 02 03 04 05 06 07"));
    EXPECT_EQ(gather(memory, chain, 3, 3), directed::from_hex("03 04 05"));
    EXPECT_EQ(gather(memory, chain, 6, 9), directed::from_hex("06 07"));
    EXPECT_TRUE(gather(memory, chain, 8, 1).empty());
}

// How chains end

Chain with_bytes(std::uint32_t readable_bytes, std::uint32_t writable_bytes) {
    return {.head = 0,
            .readable = {{.address = 0, .length = readable_bytes}},
            .writable = {{.address = 0, .length = writable_bytes}}};
}

TEST(ChainEnd, NeedsRoomForTheHeader) {
    EXPECT_EQ(end_of_receive(with_bytes(0, 75), 64), End::buffer_size);
    EXPECT_EQ(end_of_receive(with_bytes(0, 76), 64), End::delivered);
    EXPECT_EQ(used_length(End::delivered, 64), 76U);
    EXPECT_EQ(used_length(End::buffer_size, 64), 0U);
}

TEST(ChainEnd, JudgesTheLengthBeforeTheLink) {
    for (const bool up : {true, false}) {
        EXPECT_EQ(end_of_transmit(with_bytes(25, 0), up), End::tx_length);
        EXPECT_EQ(end_of_transmit(with_bytes(1'531, 0), up), End::tx_length);
        EXPECT_EQ(end_of_transmit(with_bytes(26, 0), up), up ? End::sent : End::tx_link);
        EXPECT_EQ(end_of_transmit(with_bytes(1'530, 0), up), up ? End::sent : End::tx_link);
    }
    EXPECT_EQ(used_length(End::sent, 1'518), 0U);
    EXPECT_EQ(used_length(End::completed, 0), 1U);
}

TEST(ChainEnd, AddsTheReceivedHeader) {
    EXPECT_EQ(nic::reference::received_bytes(numbered_frame(64, 3)),
              directed::received(numbered_frame(64, 3)));
}

/// W-RNG-20: 13, 14, 1,518 and 1,519 bytes, with the link up and down.
TEST(Counters, FollowTheEndOfAChain) {
    for (const bool up : {true, false}) {
        nic::reference::Counters counters{9};
        for (const std::uint32_t bytes : {13U, 14U, 1'518U, 1'519U}) {
            counters.add(Counter::tx_fetched);
            counters.end(1, end_of_transmit(with_bytes(12 + bytes, 0), up), bytes);
        }
        EXPECT_EQ(counters.value(Counter::tx_fetched), 4U);
        EXPECT_EQ(counters.value(Counter::tx_sent), up ? 2U : 0U);
        EXPECT_EQ(counters.value(Counter::tx_length), 2U);
        EXPECT_EQ(counters.value(Counter::tx_link), up ? 0U : 2U);
        EXPECT_EQ(counters.bytes(1), 1'532U);
        EXPECT_EQ(counters.bytes(3), 0U);
    }
}

TEST(Counters, LeaveOutWhatHasNoFrame) {
    nic::reference::Counters counters{9};
    counters.end(0, End::buffer_size, 64);
    counters.end(8, End::completed, 0);
    counters.end(0, End::delivered, 64);
    EXPECT_EQ(counters.value(Counter::rx_buffer_size), 1U);
    EXPECT_EQ(counters.value(Counter::rx_delivered), 1U);
    EXPECT_EQ(counters.bytes(0), 64U);
    EXPECT_EQ(counters.bytes(8), 0U);
}

// Limiter and wire

constexpr std::uint32_t kFloor = 9'765;
constexpr std::uint64_t kLongest = 1'518;

Bucket started(std::uint32_t rate, std::uint32_t depth) {
    Bucket bucket;
    bucket.set_rate(0, rate);
    bucket.set_depth(0, depth);
    bucket.fill(0);
    return bucket;
}

/// W-RNG-21
TEST(Limiter, HoldsTheThirdFrame) {
    Bucket bucket = started(kFloor, 3'036);
    for (int frame = 0; frame < 2; ++frame) {
        EXPECT_EQ(bucket.passes_at(0, kLongest), 0U);
        bucket.take(0, kLongest);
    }
    EXPECT_EQ(bucket.passes_at(0, kLongest), 1'243'626U);
    EXPECT_EQ(bucket.passes_at(1'000'000, kLongest), 1'243'626U);
    EXPECT_FALSE(bucket.passes(1'243'625, kLongest));
    EXPECT_TRUE(bucket.passes(1'243'626, kLongest));
}

/// W-RNG-01: 216 frames of 14 bytes pass at once.
TEST(Limiter, PassesTheFramesOfAWholeRing) {
    Bucket bucket = started(kFloor, 3'036);
    std::uint64_t now = 0;
    std::vector<std::uint64_t> times;
    for (int frame = 0; frame < 256; ++frame) {
        now = bucket.passes_at(now, 14).value_or(0);
        bucket.take(now, 14);
        times.push_back(now);
    }
    EXPECT_EQ(std::ranges::count(times, 0U), 216);
    EXPECT_EQ(times.at(216), 1'639U);
    EXPECT_EQ(times.at(217), 13'109U);
    EXPECT_EQ(times.back(), 448'951U);
}

/// W-RNG-32: what is left behind a frame counts for the next one.
TEST(Limiter, RoundsOnlyTheTime) {
    Bucket bucket = started(kFloor, 3'036);
    bucket.take(0, kLongest);
    bucket.take(0, kLongest);
    bucket.take(1'243'626, kLongest);
    EXPECT_EQ(bucket.passes_at(1'243'626, kLongest), 2'487'251U);
}

/// W-RNG-29: a lower depth cuts at once, and a higher one adds nothing.
TEST(Limiter, CutsTheTokensWithTheDepth) {
    Bucket bucket = started(kFloor, 1'250'000);
    bucket.set_depth(0, 3'036);
    bucket.take(0, kLongest);
    bucket.take(0, kLongest);
    EXPECT_EQ(bucket.passes_at(0, kLongest), 1'243'626U);
    bucket.set_depth(0, 1'250'000);
    EXPECT_EQ(bucket.passes_at(0, kLongest), 1'243'626U);
}

TEST(Limiter, KeepsWhatFlowedInBeforeANewRate) {
    Bucket bucket = started(10'000, 1'518);
    bucket.take(0, kLongest);
    // Half of the 12,144,000,000 tokens after 607,200 ns.
    bucket.set_rate(607'200, 20'000);
    EXPECT_EQ(bucket.passes_at(607'200, kLongest), 910'800U);
}

TEST(Limiter, NeverPassesWithoutRateOrDepth) {
    Bucket stopped = started(0, 1'518);
    EXPECT_EQ(stopped.passes_at(0, kLongest), 0U);
    stopped.take(0, kLongest);
    EXPECT_EQ(stopped.passes_at(5, 14), std::nullopt);
    const Bucket shallow = started(kFloor, 1'517);
    EXPECT_EQ(shallow.passes_at(0, kLongest), std::nullopt);
}

/// The product of rate and time would not fit in 64 bits.
TEST(Limiter, IsFullAfterALongTime) {
    Bucket bucket = started(0xFFFFFFFF, 0xFFFFFFFF);
    bucket.take(0, kLongest);
    EXPECT_TRUE(bucket.passes(std::uint64_t{1} << 60U, 0xFFFFFFFF));
}

TEST(Wire, TakesWholeNanoseconds) {
    using nic::reference::wire_ns;
    EXPECT_EQ(wire_ns(14, 10'000'000), 12U);
    EXPECT_EQ(wire_ns(60, 10'000'000), 48U);
    EXPECT_EQ(wire_ns(64, 10'000'000), 52U);
    EXPECT_EQ(wire_ns(1'518, 10'000'000), 1'215U);
    EXPECT_EQ(wire_ns(14, 1'000'000), 112U);
    EXPECT_EQ(wire_ns(60, 1'000'000), 480U);
    EXPECT_EQ(wire_ns(1'518, 1'000'000), 12'144U);
}

/// W-RNG-25: queues 1, 3, 5 and 7 in turn.
TEST(Wire, ServesTheQueuesInTurn) {
    using nic::reference::next_on_the_wire;
    constexpr std::uint32_t kAll = 0b1010'1010;
    std::optional<std::uint32_t> last;
    std::vector<std::uint32_t> order;
    for (int frame = 0; frame < 6; ++frame) {
        last = next_on_the_wire(kAll, last);
        order.push_back(*last);
    }
    EXPECT_EQ(order, (std::vector<std::uint32_t>{1, 3, 5, 7, 1, 3}));
    EXPECT_EQ(next_on_the_wire(0b0010'0010, 5), 1U);
    EXPECT_EQ(next_on_the_wire(0b0010'0000, 5), 5U);
}

TEST(Queue, HasItsDirectionByItsNumber) {
    using nic::reference::direction_of;
    EXPECT_EQ(direction_of(kReceiveQueue, 4), Direction::receive);
    EXPECT_EQ(direction_of(7, 4), Direction::transmit);
    EXPECT_EQ(direction_of(kControlQueue, 4), Direction::control);
    EXPECT_EQ(direction_of(4, 2), Direction::control);
}

}  // namespace
