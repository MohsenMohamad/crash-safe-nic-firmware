#include "host/explore/guest.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "host/reference/ring.hpp"
#include "interface/testbench.hpp"

namespace nic::explore {
namespace {

std::uint32_t half(const Guest& guest, std::uint64_t base, std::uint64_t address) {
    const auto at = static_cast<std::size_t>(address - base);
    return std::to_integer<std::uint32_t>(guest.bytes().at(at)) |
           (std::to_integer<std::uint32_t>(guest.bytes().at(at + 1)) << 8U);
}

/// The flags of the first descriptor of the newest chain.
std::uint32_t newest_flags(Guest& guest, std::uint32_t queue) {
    const std::uint64_t base = guest.regions().front().address;
    const RingSetup ring = Guest::ring(queue);
    const std::uint32_t index = half(guest, base, ring.available + 2);
    const std::uint32_t head =
        half(guest, base, ring.available + 4 + (std::uint64_t{2} * ((index - 1) % ring.size)));
    return half(guest, base, ring.descriptors + (std::uint64_t{16} * head) + 12);
}

TEST(Guest, OffersWhatEachQueueNeeds) {
    constexpr std::uint32_t kNext = 1;
    constexpr std::uint32_t kWritable = 2;
    Guest guest{3};
    guest.offer_buffer(0);
    EXPECT_EQ(newest_flags(guest, 0), kWritable);
    guest.offer_frame(1);
    EXPECT_EQ(newest_flags(guest, 1), 0U);
    guest.offer_command(2, std::array<std::uint8_t, 2>{1, 2});
    EXPECT_EQ(newest_flags(guest, 2), kNext);
}

TEST(Guest, KeepsItsRingsInTheirRegion) {
    Guest guest{3};
    const std::vector<GuestRegion> regions = guest.regions();
    ASSERT_EQ(regions.size(), 1U);
    std::uint64_t end = regions[0].address;
    for (std::uint32_t queue = 0; queue < 3; ++queue) {
        const RingSetup ring = Guest::ring(queue);
        EXPECT_GE(ring.descriptors, end);
        EXPECT_EQ(ring.descriptors % 16, 0U);
        EXPECT_EQ(ring.available % 2, 0U);
        EXPECT_EQ(ring.used % 4, 0U);
        end = ring.used + 4 + (std::uint64_t{8} * ring.size);
    }
    EXPECT_LE(end, regions[0].address + regions[0].bytes.size());
}

TEST(Guest, ComesBackAndStartsAgain) {
    Guest guest{3};
    const std::vector<std::byte> empty = guest.bytes();
    guest.offer_buffer(0);
    const std::vector<std::byte> offered = guest.bytes();
    guest.offer_buffer(0);
    guest.restore(offered);
    EXPECT_EQ(guest.bytes(), offered);
    guest.clear();
    EXPECT_EQ(guest.bytes(), empty);
}

}  // namespace
}  // namespace nic::explore
