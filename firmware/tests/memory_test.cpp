// The memory functions of the RV32 build, compiled natively under other names and
// compared with the C library for every size, offset and overlap in a small block.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <numeric>
#include <span>

extern "C" {
void* rv32_memcpy(void* destination, const void* source, std::size_t size);
void* rv32_memmove(void* destination, const void* source, std::size_t size);
void* rv32_memset(void* destination, int value, std::size_t size);
int rv32_memcmp(const void* left, const void* right, std::size_t size);
}

namespace {

constexpr std::size_t block_size = 24;
using Block = std::array<std::uint8_t, block_size>;

Block numbered() {
    Block block{};
    std::ranges::iota(block, std::uint8_t{0xF4});  // Passes 0x00 on the way.
    return block;
}

// The address of this byte, or the end of the block.
template <typename Bytes>
auto* at(Bytes& block, std::size_t offset) {
    return std::span(block).subspan(offset).data();
}

TEST(Memory, CopiesAndMovesLikeTheLibrary) {
    for (std::size_t from = 0; from <= block_size; from++) {
        for (std::size_t to = 0; to <= block_size; to++) {
            for (std::size_t size = 0; size + std::max(from, to) <= block_size; size++) {
                Block moved = numbered();
                Block expected = numbered();
                EXPECT_EQ(rv32_memmove(at(moved, to), at(moved, from), size), at(moved, to));
                std::memmove(at(expected, to), at(expected, from), size);
                ASSERT_EQ(moved, expected) << from << " to " << to << ", " << size << " bytes";

                const Block source = numbered();
                Block copied{};
                expected = {};
                EXPECT_EQ(rv32_memcpy(at(copied, to), at(source, from), size), at(copied, to));
                std::memcpy(at(expected, to), at(source, from), size);
                ASSERT_EQ(copied, expected) << from << " to " << to << ", " << size << " bytes";
            }
        }
    }
}

TEST(Memory, SetsTheLowByteOfTheValue) {
    for (std::size_t to = 0; to <= block_size; to++) {
        for (std::size_t size = 0; size + to <= block_size; size++) {
            // Aligned, so that `to` covers every position within a word.
            alignas(std::uint32_t) Block block = numbered();
            Block expected = numbered();
            EXPECT_EQ(rv32_memset(at(block, to), 0x1A5, size), at(block, to));
            std::memset(at(expected, to), 0xA5, size);
            ASSERT_EQ(block, expected) << size << " bytes at " << to;
        }
    }
}

TEST(Memory, ComparesBytesAsUnsigned) {
    const Block left = numbered();
    EXPECT_EQ(rv32_memcmp(left.data(), left.data(), block_size), 0);
    for (std::size_t changed = 0; changed < block_size; changed++) {
        Block right = left;
        right.at(changed) ^= 0x80U;
        EXPECT_EQ(rv32_memcmp(left.data(), right.data(), changed), 0);
        const bool less = left.at(changed) < right.at(changed);
        EXPECT_EQ(rv32_memcmp(left.data(), right.data(), block_size) < 0, less);
        EXPECT_EQ(rv32_memcmp(right.data(), left.data(), block_size) > 0, less);
    }
}

}  // namespace
