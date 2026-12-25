#include "adapter/split_ring.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "adapter/guest_memory.hpp"
#include "guest_driver.h"
#include "support.hpp"

namespace {

constexpr std::uint16_t kSize = 4;
constexpr std::uint64_t kMemorySize = 0x4000;
constexpr std::uint64_t kUserBase = 0x7f0000000000;
constexpr std::uint64_t kGuestBase = 0x100000;
constexpr std::uint64_t kBuffers = kGuestBase + 0x1000;
constexpr std::uint64_t kUnmapped = kGuestBase + kMemorySize;

/// The cause codes of docs/spec/host-interface.md, table of bad ring contents.
enum Cause : std::uint8_t {
    kPendingCount = 1,
    kIndex = 2,
    kChainLength = 3,
    kAddress = 4,
    kIndirect = 5,
    kOrder = 6,
};

/// A ring with four entries at the start of guest memory.
class SplitRingTest : public testing::Test {
  protected:
    SplitRingTest() {
        const std::array<nic::MemoryRegion, 1> regions{{{.guest_address = kGuestBase,
                                                         .size = kMemorySize,
                                                         .user_address = kUserBase,
                                                         .file_offset = 0}}};
        std::vector<nic::UniqueFd> files;
        files.push_back(file_.file());
        auto mapped = nic::GuestMemory::map(regions, files);
        EXPECT_TRUE(mapped);
        memory_ = std::move(*mapped);
    }

    [[nodiscard]] void* driver() const { return file_.bytes().data(); }

    [[nodiscard]] nic::RingAddresses addresses() const {
        return {.descriptors = kUserBase,
                .available = kUserBase + ring_available_offset(driver(), kSize),
                .used = kUserBase + ring_used_offset(driver(), kSize)};
    }

    [[nodiscard]] nic::SplitRing open(std::uint16_t next = 0) const {
        auto ring = nic::SplitRing::open(memory_, addresses(), kSize, next);
        EXPECT_TRUE(ring);
        return *ring;
    }

    void describe(unsigned index, std::uint64_t address, std::uint32_t length,
                  std::uint16_t flags = 0, std::uint16_t next = 0) const {
        ring_describe(driver(), kSize, index, address, length, flags, next);
    }

    /// The cause of the error at the next fetch, or 0.
    [[nodiscard]] int cause() const {
        auto ring = open();
        const auto chain = ring.fetch();
        EXPECT_EQ(ring.next(), chain && *chain ? 1 : 0) << "a bad chain is not fetched";
        return chain ? 0 : std::to_underlying(chain.error());
    }

    support::SharedMemory file_{kMemorySize};
    nic::GuestMemory memory_;
};

TEST_F(SplitRingTest, AnEmptyRingHasNoChain) {
    const auto chain = open().fetch();
    ASSERT_TRUE(chain);
    EXPECT_FALSE(*chain);
}

TEST_F(SplitRingTest, AChainIsReadInItsOrder) {
    describe(2, kBuffers, 2, linux_next, 0);
    describe(0, kBuffers + 0x100, 3, linux_next, 3);
    describe(3, kBuffers + 0x200, 4, linux_write);
    ring_publish(driver(), kSize, 2);
    std::ranges::copy(support::from_hex("0102"), file_.bytes().subspan(0x1000).begin());
    std::ranges::copy(support::from_hex("030405"), file_.bytes().subspan(0x1100).begin());

    auto ring = open();
    const auto chain = ring.fetch();
    ASSERT_TRUE(chain && *chain);
    EXPECT_EQ((*chain)->head, 2);
    EXPECT_EQ(nic::readable_size(**chain), 5);
    EXPECT_EQ(nic::writable_size(**chain), 4);
    EXPECT_EQ(nic::read_bytes(**chain, 100), support::from_hex("0102030405"));
    EXPECT_EQ(nic::read_bytes(**chain, 3), support::from_hex("010203"));
    const auto after = ring.fetch();
    ASSERT_TRUE(after);
    EXPECT_FALSE(*after);
}

TEST_F(SplitRingTest, BytesAreSpreadOverWritableDescriptors) {
    describe(0, kBuffers, 2, linux_write | linux_next, 1);
    describe(1, kBuffers + 0x100, 4, linux_write);
    ring_publish(driver(), kSize, 0);
    auto ring = open();
    const auto chain = ring.fetch();
    ASSERT_TRUE(chain && *chain);
    nic::write_bytes(**chain, support::from_hex("0a0b0c"));
    const auto bytes = file_.bytes();
    EXPECT_EQ(bytes[0x1000], 0x0a);
    EXPECT_EQ(bytes[0x1001], 0x0b);
    EXPECT_EQ(bytes[0x1100], 0x0c);
    EXPECT_EQ(bytes[0x1101], 0);
}

// RNG-02 and RNG-04: head and length in the used element, then the index.
TEST_F(SplitRingTest, ACompletedChainIsInTheUsedRing) {
    describe(3, kBuffers, 64, linux_write);
    ring_publish(driver(), kSize, 3);
    auto ring = open();
    const auto chain = ring.fetch();
    ASSERT_TRUE(chain && *chain);
    EXPECT_EQ(ring_used_index(driver(), kSize), 0);
    static_cast<void>(ring.complete(**chain, 42));
    EXPECT_EQ(ring_used_index(driver(), kSize), 1);
    EXPECT_EQ(ring_used_head(driver(), kSize, 0), 3);
    EXPECT_EQ(ring_used_length(driver(), kSize, 0), 42);
    EXPECT_EQ(ring_used_flags(driver(), kSize), 0);  // RNG-06
}

// RNG-01: 16-bit indices wrap, and the slot is the index modulo the size.
TEST_F(SplitRingTest, IndicesWrap) {
    constexpr std::array<std::uint16_t, 4> kHeads{2, 0, 3, 1};
    for (std::uint16_t i = 0; i < kSize; ++i) {
        describe(i, kBuffers, i + 1U, linux_write);
    }
    ring_set_available_index(driver(), kSize, 65534);
    auto ring = open(65534);
    for (const std::uint16_t head : kHeads) {
        ring_publish(driver(), kSize, head);
    }
    for (const std::uint16_t head : kHeads) {
        const auto chain = ring.fetch();
        ASSERT_TRUE(chain && *chain);
        EXPECT_EQ((*chain)->head, head);
        static_cast<void>(ring.complete(**chain, 1));
        EXPECT_EQ(ring_used_index(driver(), kSize), ring.next());
    }
    EXPECT_EQ(ring.next(), 2);
    EXPECT_EQ(ring_used_index(driver(), kSize), 2);
    // Index 65534 is slot 2, index 0 is slot 0.
    EXPECT_EQ(ring_used_head(driver(), kSize, 2), 2);
    EXPECT_EQ(ring_used_head(driver(), kSize, 3), 0);
    EXPECT_EQ(ring_used_head(driver(), kSize, 0), 3);
    EXPECT_EQ(ring_used_head(driver(), kSize, 1), 1);
}

TEST_F(SplitRingTest, TheDriverCanRefuseNotifications) {  // RNG-03
    describe(0, kBuffers, 1, linux_write);
    auto ring = open();
    for (const std::uint16_t flags : {std::uint16_t{0}, linux_no_interrupt, std::uint16_t{0}}) {
        ring_set_available_flags(driver(), kSize, flags);
        ring_publish(driver(), kSize, 0);
        const auto chain = ring.fetch();
        ASSERT_TRUE(chain && *chain);
        EXPECT_EQ(ring.complete(**chain, 0), flags == 0);
    }
}

TEST_F(SplitRingTest, Rng10PendingCount) {
    describe(0, kBuffers, 1);
    ring_set_available_index(driver(), kSize, kSize);
    EXPECT_EQ(cause(), 0);
    ring_set_available_index(driver(), kSize, kSize + 1);
    EXPECT_EQ(cause(), kPendingCount);
    // One less than the next index is 65,535 pending chains.
    ring_set_available_index(driver(), kSize, 65535);
    EXPECT_EQ(cause(), kPendingCount);
}

TEST_F(SplitRingTest, Rng11Head) {
    describe(3, kBuffers, 1);
    ring_publish(driver(), kSize, 3);
    EXPECT_EQ(cause(), 0);
    ring_set_available_index(driver(), kSize, 0);
    ring_publish(driver(), kSize, 4);
    EXPECT_EQ(cause(), kIndex);
}

TEST_F(SplitRingTest, Rng11Next) {
    ring_publish(driver(), kSize, 0);
    describe(3, kBuffers, 1);
    describe(0, kBuffers, 1, linux_next, 3);
    EXPECT_EQ(cause(), 0);
    describe(0, kBuffers, 1, linux_next, 4);
    EXPECT_EQ(cause(), kIndex);
    describe(0, kBuffers, 1, 0, 4);  // without the flag, the field means nothing
    EXPECT_EQ(cause(), 0);
}

TEST_F(SplitRingTest, Rng12ChainLength) {
    ring_publish(driver(), kSize, 0);
    describe(0, kBuffers, 1, linux_next, 1);
    describe(1, kBuffers, 1, linux_next, 2);
    describe(2, kBuffers, 0, linux_next, 3);  // zero length still counts
    describe(3, kBuffers, 1);
    EXPECT_EQ(cause(), 0);
    describe(3, kBuffers, 1, linux_next, 0);
    EXPECT_EQ(cause(), kChainLength);
    describe(0, kBuffers, 1, linux_next, 0);
    EXPECT_EQ(cause(), kChainLength);
}

TEST_F(SplitRingTest, Rng13Address) {
    ring_publish(driver(), kSize, 0);
    describe(0, kUnmapped - 16, 16);
    EXPECT_EQ(cause(), 0);
    describe(0, kUnmapped - 16, 17);
    EXPECT_EQ(cause(), kAddress);
    describe(0, 0xFFFFFFFFFFFFFFFF, 2);
    EXPECT_EQ(cause(), kAddress);
    describe(0, kUnmapped, 0);  // the address of an empty buffer is not checked
    EXPECT_EQ(cause(), 0);
}

TEST_F(SplitRingTest, Rng14Indirect) {
    ring_publish(driver(), kSize, 0);
    describe(0, kBuffers, 16);
    EXPECT_EQ(cause(), 0);
    describe(0, kBuffers, 16, linux_indirect);
    EXPECT_EQ(cause(), kIndirect);
}

TEST_F(SplitRingTest, Rng15Order) {
    ring_publish(driver(), kSize, 0);
    describe(0, kBuffers, 1, linux_next, 1);
    describe(1, kBuffers, 1, linux_write);
    EXPECT_EQ(cause(), 0);
    describe(0, kBuffers, 1, linux_next | linux_write, 1);
    describe(1, kBuffers, 1);
    EXPECT_EQ(cause(), kOrder);
}

// "The first bad descriptor decides, with its lowest cause code."
TEST_F(SplitRingTest, TheFirstBadDescriptorDecides) {
    ring_publish(driver(), kSize, 0);
    describe(0, kUnmapped, 1, linux_indirect);
    EXPECT_EQ(cause(), kAddress);
    describe(0, kBuffers, 1, linux_indirect | linux_next, 1);
    describe(1, kUnmapped, 1);
    EXPECT_EQ(cause(), kIndirect);
    describe(0, kBuffers, 1, linux_write | linux_next, 1);
    describe(1, kBuffers, 1, linux_indirect);
    EXPECT_EQ(cause(), kIndirect);
    describe(0, kUnmapped, 1);
    ring_set_available_index(driver(), kSize, kSize + 1);
    EXPECT_EQ(cause(), kPendingCount);
}

TEST_F(SplitRingTest, ABadChainStaysUnused) {
    describe(0, kUnmapped, 1);
    ring_publish(driver(), kSize, 0);
    auto ring = open();
    EXPECT_FALSE(ring.fetch());
    EXPECT_FALSE(ring.fetch());
    EXPECT_EQ(ring.next(), 0);
    EXPECT_EQ(ring_used_index(driver(), kSize), 0);
}

struct BadRing {
    std::string name;
    std::uint64_t nic::RingAddresses::* part = nullptr;
    /// From the start of memory, for a ring with four entries.
    std::uint64_t legal = 0;
    std::uint64_t illegal = 0;
};

class RingAddress : public SplitRingTest, public testing::WithParamInterface<BadRing> {};

// The sizes are 4 * 16, 4 + 4 * 2 and 4 + 4 * 8 bytes, and the alignments are 16,
// 2 and 4 (virtio 1.3, section 2.7).
INSTANTIATE_TEST_SUITE_P(
    Parts, RingAddress,
    testing::Values(
        BadRing{"DescriptorEnd", &nic::RingAddresses::descriptors, kMemorySize - 64,
                kMemorySize - 48},
        BadRing{"AvailableEnd", &nic::RingAddresses::available, kMemorySize - 12, kMemorySize - 10},
        BadRing{"UsedEnd", &nic::RingAddresses::used, kMemorySize - 36, kMemorySize - 32},
        BadRing{"DescriptorAlignment", &nic::RingAddresses::descriptors, 0x1010, 0x1008},
        BadRing{"AvailableAlignment", &nic::RingAddresses::available, 0x1002, 0x1001},
        BadRing{"UsedAlignment", &nic::RingAddresses::used, 0x1004, 0x1002}),
    [](const auto& test) { return test.param.name; });

TEST_P(RingAddress, IsChecked) {
    auto ring = addresses();
    ring.*GetParam().part = kUserBase + GetParam().legal;
    EXPECT_TRUE(nic::SplitRing::open(memory_, ring, kSize, 0));
    ring.*GetParam().part = kUserBase + GetParam().illegal;
    EXPECT_FALSE(nic::SplitRing::open(memory_, ring, kSize, 0));
}

TEST_F(SplitRingTest, ARingNeedsASize) {
    EXPECT_FALSE(nic::SplitRing::open(memory_, addresses(), 0, 0));
}

}  // namespace
