#include "adapter/guest_memory.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <utility>
#include <vector>

#include "support.hpp"

namespace {

constexpr std::uint64_t kPage = 0x1000;

/// Two regions that touch each other in guest addresses, as the memory below and
/// above 4 GiB of a PC never does, but a hostile front-end may.
class GuestMemoryTest : public testing::Test {
  protected:
    GuestMemoryTest() {
        for (std::size_t i = 0; i < file_.bytes().size(); ++i) {
            file_.bytes()[i] = static_cast<std::uint8_t>(i / kPage);
        }
        files_.push_back(file_.file());
        files_.push_back(file_.file());
        auto mapped = nic::GuestMemory::map(regions_, files_);
        EXPECT_TRUE(mapped);
        memory_ = std::move(*mapped);
    }

    std::array<nic::MemoryRegion, 2> regions_{{
        {.guest_address = 0x10000, .size = kPage, .user_address = 0x500000, .file_offset = 0},
        {.guest_address = 0x11000,
         .size = kPage,
         .user_address = 0x700000,
         .file_offset = 2 * kPage},
    }};
    support::SharedMemory file_{3 * kPage};
    std::vector<nic::UniqueFd> files_;
    nic::GuestMemory memory_;
};

TEST_F(GuestMemoryTest, FindsEachRegionAtItsFileOffset) {
    const auto first = memory_.at_guest_address(0x10000, kPage);
    ASSERT_TRUE(first);
    EXPECT_EQ(first->size(), kPage);
    EXPECT_EQ(first->front(), 0);
    const auto second = memory_.at_guest_address(0x11000, kPage);
    ASSERT_TRUE(second);
    EXPECT_EQ(second->front(), 2);
    EXPECT_EQ(second->back(), 2);
    const auto by_user_address = memory_.at_user_address(0x700010, 4);
    ASSERT_TRUE(by_user_address);
    EXPECT_EQ(by_user_address->data(), second->subspan(0x10).data());
}

TEST_F(GuestMemoryTest, SharesTheMemory) {
    const auto range = memory_.at_guest_address(0x11004, 1);
    ASSERT_TRUE(range);
    range->front() = 0xAB;
    EXPECT_EQ(file_.bytes()[(2 * kPage) + 4], 0xAB);
}

// RNG-13: inside one region.
TEST_F(GuestMemoryTest, RefusesARangeThatLeavesItsRegion) {
    EXPECT_TRUE(memory_.at_guest_address(0x10FFF, 1));
    EXPECT_FALSE(memory_.at_guest_address(0x10FFF, 2));
    EXPECT_TRUE(memory_.at_guest_address(0x11FFF, 1));
    EXPECT_FALSE(memory_.at_guest_address(0x12000, 1));
    EXPECT_FALSE(memory_.at_guest_address(0x0FFFF, 1));
}

// RNG-13: the end of the range is 2^64 or more.
TEST_F(GuestMemoryTest, RefusesARangeThatOverflows) {
    EXPECT_FALSE(memory_.at_guest_address(0xFFFFFFFFFFFFFFFF, 2));
    EXPECT_FALSE(memory_.at_guest_address(0x10000, 0xFFFFFFFFFFFFFFFF));
    EXPECT_FALSE(memory_.at_guest_address(0x10800, 0xFFFFFFFFFFFFF900));
}

// Access behind the end of the file would end the device with SIGBUS.
TEST_F(GuestMemoryTest, RefusesARegionBehindTheEndOfItsFile) {
    std::array<nic::MemoryRegion, 1> region{
        {{.guest_address = 0, .size = kPage, .user_address = 0, .file_offset = 2 * kPage}}};
    EXPECT_TRUE(nic::GuestMemory::map(region, files_));
    region.at(0).size = kPage + 1;
    EXPECT_FALSE(nic::GuestMemory::map(region, files_));
}

TEST_F(GuestMemoryTest, RefusesAFileThatCannotBeMapped) {
    std::array<int, 2> ends{};
    ASSERT_EQ(::pipe(ends.data()), 0);
    std::vector<nic::UniqueFd> files;
    files.emplace_back(ends[0]);
    const nic::UniqueFd other{ends[1]};
    EXPECT_FALSE(nic::GuestMemory::map(std::span{regions_}.first(1), files));
}

TEST(GuestMemory, WithoutRegionsHoldsNothing) {
    EXPECT_FALSE(nic::GuestMemory{}.at_guest_address(0, 1));
    EXPECT_FALSE(nic::GuestMemory{}.at_user_address(0, 1));
}

}  // namespace
