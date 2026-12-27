// The checks of RNG-10 to RNG-15 on one ring in memory. RNG-16 depends on the queue.

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <expected>
#include <limits>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "adapter/memory_table.hpp"
#include "adapter/split_ring.hpp"
#include "model/tests/guest.hpp"

namespace nic {
namespace {

constexpr std::uint16_t kSize = 8;
constexpr std::uint64_t kStart = 0x10000;
constexpr std::uint64_t kBytes = 0x4000;
constexpr std::uint64_t kEnd = kStart + kBytes;
constexpr std::uint64_t kGood = kStart + 0x3000;
constexpr std::uint64_t kLastAddress = std::numeric_limits<std::uint64_t>::max();

class Rings : public testing::Test {
  public:
    using Found = std::expected<std::optional<CheckedChain>, RingError>;

    Rings() : ram_{kStart, kBytes}, ring_{ram_, kStart, kSize} {}

    [[nodiscard]] static std::span<std::uint8_t> part(GuestRam& ram, std::uint64_t address,
                                                      std::uint64_t bytes) {
        const auto found = ram.at(address, bytes);
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): bytes too.
        return {reinterpret_cast<std::uint8_t*>(found.data()), found.size()};
    }
    [[nodiscard]] std::optional<RingParts> parts() {
        const RingSetup& setup = ring_.setup();
        return RingParts::at(part(ram_, setup.descriptors, RingParts::descriptor_bytes(kSize)),
                             part(ram_, setup.available, RingParts::available_bytes(kSize)),
                             part(ram_, setup.used, RingParts::used_bytes(kSize)), kSize);
    }
    [[nodiscard]] MemoryTable table() {
        // The second region begins where the first one ends.
        return MemoryTable{{{.guest_address = kStart, .bytes = part(ram_, kStart, kBytes)},
                            {.guest_address = kEnd, .bytes = second_}}};
    }
    [[nodiscard]] Found look(std::uint16_t next = 0) {
        const auto ring = parts();
        return ring ? ring->look(ring->available_index(), next, table()) : Found{};
    }
    /// The chain 0, 1, 2 ... with these descriptors.
    [[nodiscard]] Found look_at(const std::vector<Descriptor>& descriptors) {
        std::uint32_t index = 0;
        for (const Descriptor& descriptor : descriptors) {
            ring_.describe(index++, descriptor);
        }
        ring_.publish(0);
        ring_.offer(0);
        return look();
    }

    /// A head that no ring has if there is no chain.
    [[nodiscard]] static CheckedChain chain(const Found& found) {
        return found.value_or(std::nullopt)
            .value_or(CheckedChain{.head = 0xFFFF, .readable = {}, .writable = {}});
    }

    GuestRam ram_;
    std::array<std::uint8_t, 64> second_{};
    DriverRing ring_;
};

using enum RingError;

TEST_F(Rings, EmptyRingHasNoChain) {
    const Found found = look();
    ASSERT_TRUE(found);
    EXPECT_FALSE(*found);
}

// RNG-01 and RNG-10, also over the wrap of the index.
TEST_F(Rings, PendingCount) {
    ring_.describe(0, {.address = kGood, .length = 1});
    for (const std::uint16_t next : std::array<std::uint16_t, 4>{0, 5, 65'530, 65'535}) {
        ring_.publish(static_cast<std::uint16_t>(next + kSize));
        EXPECT_TRUE(look(next)) << next;
        ring_.publish(static_cast<std::uint16_t>(next + kSize + 1));
        EXPECT_EQ(look(next).error(), pending_count) << next;
        ring_.publish(static_cast<std::uint16_t>(next - 1));
        EXPECT_EQ(look(next).error(), pending_count) << next;
    }
}

TEST_F(Rings, TakesTheHeadOfItsSlot) {
    ring_.publish(65'535);
    ring_.describe(3, {.address = kGood + 3, .length = 1});
    ring_.describe(4, {.address = kGood + 4, .length = 1});
    ring_.offer(3);  // Slot 7.
    ring_.offer(4);  // Slot 0.
    EXPECT_EQ(chain(look(65'535)).head, 3);
    EXPECT_EQ(chain(look(0)).head, 4);
}

// RNG-11.
TEST_F(Rings, IndicesStayInTheRing) {
    ring_.describe(7, {.address = kGood, .length = 1});
    ring_.offer(7);
    EXPECT_EQ(chain(look()).head, 7);
    ring_.publish(0);
    ring_.offer(8);
    EXPECT_EQ(look().error(), index);

    EXPECT_TRUE(look_at({{.address = kGood, .length = 1, .flags = kNext, .next = 7}}));
    EXPECT_EQ(look_at({{.address = kGood, .length = 1, .flags = kNext, .next = 8}}).error(), index);
    // Without the flag the field means nothing.
    EXPECT_TRUE(look_at({{.address = kGood, .length = 1, .flags = 0, .next = 8}}));
}

/// A chain through descriptors 0 to count - 1. `last` is the last one.
std::vector<Descriptor> chain_of(std::uint16_t count, const Descriptor& last) {
    std::vector<Descriptor> chain;
    for (std::uint16_t i = 1; i < count; ++i) {
        chain.push_back({.address = kGood, .length = 1, .flags = kNext, .next = i});
    }
    chain.push_back(last);
    return chain;
}

// RNG-12.
TEST_F(Rings, ChainHasAtMostTheRingSize) {
    const Found full = look_at(chain_of(kSize, {.address = kGood, .length = 1}));
    ASSERT_TRUE(full);
    EXPECT_EQ(chain(full).readable.size(), kSize);
    // A loop, over all descriptors and over one.
    EXPECT_EQ(look_at(chain_of(kSize, {.address = kGood, .length = 1, .flags = kNext})).error(),
              chain_length);
    EXPECT_EQ(look_at({{.address = kGood, .length = 1, .flags = kNext, .next = 0}}).error(),
              chain_length);
    // Descriptors without bytes count too.
    EXPECT_EQ(look_at({{.address = 0, .length = 0, .flags = kNext, .next = 0}}).error(),
              chain_length);
}

// RNG-13.
TEST_F(Rings, BufferLiesInOneRegion) {
    const auto look_at_buffer = [&](std::uint64_t address, std::uint32_t length) {
        return look_at({{.address = address, .length = length}});
    };
    EXPECT_TRUE(look_at_buffer(kStart, kBytes));
    EXPECT_EQ(look_at_buffer(kStart, kBytes + 1).error(), address);  // Into the next region.
    EXPECT_EQ(look_at_buffer(kEnd - 1, 2).error(), address);
    EXPECT_TRUE(look_at_buffer(kEnd, 64));
    EXPECT_EQ(look_at_buffer(kEnd + 1, 64).error(), address);
    EXPECT_EQ(look_at_buffer(kStart - 1, 1).error(), address);
    EXPECT_EQ(look_at_buffer(kLastAddress, 1).error(), address);
    // The sum wraps to an address inside.
    EXPECT_EQ(look_at_buffer(kLastAddress, 0x10010).error(), address);
    EXPECT_TRUE(look_at_buffer(kLastAddress, 0));  // Its address is not checked.
}

// RNG-14 and RNG-15.
TEST_F(Rings, FlagsAndOrder) {
    EXPECT_EQ(look_at({{.address = kGood, .length = 16, .flags = kIndirect}}).error(), indirect);
    EXPECT_EQ(look_at({{.address = 0, .length = 0, .flags = kIndirect}}).error(), indirect);

    const Descriptor writable{.address = kGood, .length = 4, .flags = kNext | kWrite, .next = 1};
    const Descriptor readable{.address = kGood, .length = 4, .flags = kNext, .next = 1};
    EXPECT_EQ(look_at({writable, {.address = kGood, .length = 1}}).error(), order);
    const Found mixed = look_at({readable, {.address = kGood + 8, .length = 1, .flags = kWrite}});
    ASSERT_TRUE(mixed);
    EXPECT_EQ(chain(mixed).readable.size(), 1);
    EXPECT_EQ(chain(mixed).writable.at(0).address, kGood + 8);
    // A writable descriptor without bytes is one all the same.
    EXPECT_EQ(look_at({{.address = 0, .length = 0, .flags = kNext | kWrite, .next = 1},
                       {.address = kGood, .length = 1}})
                  .error(),
              order);
}

// The first bad descriptor decides, with its lowest code.
TEST_F(Rings, FirstBadDescriptorDecides) {
    constexpr std::uint64_t kBad = 1;
    // One descriptor with several faults.
    EXPECT_EQ(
        look_at({{.address = kBad, .length = 1, .flags = kNext | kIndirect, .next = 8}}).error(),
        index);
    EXPECT_EQ(
        look_at({{.address = kGood, .length = 1, .flags = kNext | kIndirect, .next = 8}}).error(),
        index);
    EXPECT_EQ(look_at({{.address = kBad, .length = 1, .flags = kIndirect}}).error(), address);
    const Descriptor writable{.address = kGood, .length = 4, .flags = kNext | kWrite, .next = 1};
    EXPECT_EQ(look_at({writable, {.address = kGood, .length = 1, .flags = kIndirect}}).error(),
              indirect);
    // An earlier descriptor with a higher code comes first.
    EXPECT_EQ(look_at({{.address = kGood, .length = 1, .flags = kNext | kIndirect, .next = 1},
                       {.address = kBad, .length = 1}})
                  .error(),
              indirect);
    // The last descriptor that a ring allows, with and without a fault of its own.
    EXPECT_EQ(look_at(chain_of(kSize, {.address = kBad, .length = 1, .flags = kNext})).error(),
              address);
    EXPECT_EQ(look_at(chain_of(kSize, {.address = kGood, .length = 1, .flags = kNext, .next = 8}))
                  .error(),
              index);
}

TEST_F(Rings, PartsNeedTheirSizeAndAlignment) {
    const RingSetup& setup = ring_.setup();
    const auto descriptors = part(ram_, setup.descriptors, RingParts::descriptor_bytes(kSize));
    const auto available = part(ram_, setup.available, RingParts::available_bytes(kSize) + 1);
    const auto used = part(ram_, setup.used, RingParts::used_bytes(kSize) + 1);
    EXPECT_EQ(descriptors.size(), 128);
    EXPECT_EQ(available.size() - 1, 20);
    EXPECT_EQ(used.size() - 1, 68);
    EXPECT_TRUE(RingParts::at(descriptors, available.first(20), used.first(68), kSize));
    EXPECT_FALSE(RingParts::at(descriptors.first(127), available, used, kSize));
    EXPECT_FALSE(RingParts::at(descriptors, available.first(19), used, kSize));
    EXPECT_FALSE(RingParts::at(descriptors, available, used.first(67), kSize));
    EXPECT_FALSE(RingParts::at(descriptors, available.subspan(1), used, kSize));
    EXPECT_FALSE(RingParts::at(descriptors, available, used.subspan(1), kSize));
    EXPECT_FALSE(RingParts::at(descriptors, available, used, 0));
}

TEST_F(Rings, ChainIsLocatedInAnotherTable) {
    const Found found = look_at({{.address = kGood, .length = 4, .flags = kNext, .next = 1},
                                 {.address = 0, .length = 0, .flags = kNext, .next = 2},
                                 {.address = kGood + 4, .length = 8, .flags = kWrite}});
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(total_size(chain(found).readable), 4);
    EXPECT_EQ(total_size(chain(found).writable), 8);

    std::array<std::uint8_t, 12> other{1, 2, 3, 4};
    const Chain located =
        locate(chain(found), MemoryTable{{{.guest_address = kGood, .bytes = other}}})
            .value_or(Chain{});
    EXPECT_EQ(read_bytes(located, 99), (std::vector<std::uint8_t>{1, 2, 3, 4}));
    ASSERT_EQ(located.writable.size(), 1);
    EXPECT_EQ(located.writable.front().data(), &other.at(4));
    EXPECT_FALSE(locate(chain(found), MemoryTable{{{.guest_address = kGood,
                                                    .bytes = std::span{other}.first(11)}}}));
}

}  // namespace
}  // namespace nic
