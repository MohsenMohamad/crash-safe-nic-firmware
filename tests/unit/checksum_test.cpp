#include "adapter/checksum.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>

namespace {

// RFC 1071, section 3: the words 0001 f203 f4f5 f6f7 have the sum ddf2.
TEST(InternetChecksum, MatchesTheExampleOfRfc1071) {
    constexpr std::array<std::uint8_t, 8> bytes{0x00, 0x01, 0xf2, 0x03, 0xf4, 0xf5, 0xf6, 0xf7};
    EXPECT_EQ(nic::internet_checksum(bytes), 0xFFFF - 0xddf2);
}

// The words are 0102 and 0300, their sum is 0402.
TEST(InternetChecksum, PadsAnOddLengthWithZero) {
    constexpr std::array<std::uint8_t, 3> bytes{0x01, 0x02, 0x03};
    EXPECT_EQ(nic::internet_checksum(bytes), 0xFFFF - 0x0402);
}

// ffff + 0001 = 1 0000, and the carry gives 0001.
TEST(InternetChecksum, AddsTheCarryBack) {
    constexpr std::array<std::uint8_t, 4> bytes{0xff, 0xff, 0x00, 0x01};
    EXPECT_EQ(nic::internet_checksum(bytes), 0xFFFE);
}

}  // namespace
