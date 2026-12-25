#include "adapter/vhost_message.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "support.hpp"

namespace {

using support::Bytes;
using support::join;
using support::little_endian;

// Numbers and layouts are from the vhost-user protocol document of QEMU 10.2.1,
// docs/interop/vhost-user.rst.
constexpr std::uint32_t kVersion = 0x1;
constexpr std::uint32_t kReply = 0x4;
constexpr std::uint32_t kNeedReply = 0x8;

template <typename... T>
Bytes u32(T... values) {
    return little_endian(static_cast<std::uint32_t>(values)...);
}
template <typename... T>
Bytes u64(T... values) {
    return little_endian(static_cast<std::uint64_t>(values)...);
}

Bytes message(std::uint32_t request, const Bytes& payload, std::uint32_t flags = kVersion) {
    return join({u32(request, flags, payload.size()), payload});
}

struct Sample {
    std::string name;
    std::uint32_t request = 0;
    Bytes payload;
    std::size_t files = 0;
};

Bytes one_region(std::uint64_t guest = 0, std::uint64_t size = 0x1000,
                 std::uint64_t user = 0x7f0000000000, std::uint64_t offset = 0) {
    return join({u32(1, 0), u64(guest, size, user, offset)});
}

/// One legal message for each request that VHU-01 to VHU-08 need.
std::vector<Sample> legal_messages() {
    return {
        {.name = "GetFeatures", .request = 1, .payload = {}},
        {.name = "SetFeatures", .request = 2, .payload = u64(0x140000000)},
        {.name = "SetOwner", .request = 3, .payload = {}},
        {.name = "SetMemTable", .request = 5, .payload = one_region(), .files = 1},
        {.name = "SetVringNum", .request = 8, .payload = u32(8, 256)},
        {.name = "SetVringAddr",
         .request = 9,
         .payload = join({u32(8, 0), u64(0x1000, 0x2000, 0x3000, 0)})},
        {.name = "SetVringBase", .request = 10, .payload = u32(8, 65535)},
        {.name = "GetVringBase", .request = 11, .payload = u32(8, 0)},
        {.name = "SetVringKick", .request = 12, .payload = u64(8), .files = 1},
        {.name = "SetVringCall", .request = 13, .payload = u64(8), .files = 1},
        {.name = "SetVringErr", .request = 14, .payload = u64(8), .files = 1},
        {.name = "GetProtocolFeatures", .request = 15, .payload = {}},
        {.name = "SetProtocolFeatures", .request = 16, .payload = u64(0x229)},
        {.name = "GetQueueNum", .request = 17, .payload = {}},
        {.name = "SetVringEnable", .request = 18, .payload = u32(8, 1)},
        {.name = "SetBackendReqFd", .request = 21, .payload = {}, .files = 1},
        {.name = "GetConfig", .request = 24, .payload = join({u32(0, 24, 0), Bytes(24)})},
    };
}

class LegalMessage : public testing::TestWithParam<Sample> {};

INSTANTIATE_TEST_SUITE_P(Requests, LegalMessage, testing::ValuesIn(legal_messages()),
                         [](const auto& test) { return test.param.name; });

TEST_P(LegalMessage, IsAccepted) {
    const auto& [name, request, payload, files] = GetParam();
    const auto parsed = nic::parse_message(message(request, payload), files);
    ASSERT_TRUE(parsed) << parsed.error();
    EXPECT_EQ(std::to_underlying(parsed->request), request);
    EXPECT_FALSE(parsed->needs_reply);
    const auto with_reply =
        nic::parse_message(message(request, payload, kVersion | kNeedReply), files);
    ASSERT_TRUE(with_reply);
    EXPECT_TRUE(with_reply->needs_reply);
}

TEST_P(LegalMessage, IsRefusedWhenCutAnywhere) {
    const Bytes whole = message(GetParam().request, GetParam().payload);
    for (std::size_t length = 0; length < whole.size(); ++length) {
        EXPECT_FALSE(nic::parse_message(std::span{whole}.first(length), GetParam().files))
            << length;
    }
}

TEST_P(LegalMessage, IsRefusedWithAnotherPayloadSize) {
    // Here the header tells the truth about the wrong size.
    for (std::size_t size = 0; size <= GetParam().payload.size() + 1; ++size) {
        Bytes payload = GetParam().payload;
        payload.resize(size);
        EXPECT_EQ(
            nic::parse_message(message(GetParam().request, payload), GetParam().files).has_value(),
            size == GetParam().payload.size())
            << size;
    }
}

TEST_P(LegalMessage, IsRefusedWhenTheHeaderHasTheWrongSize) {
    for (const std::uint8_t difference : Bytes{1, 8, 255}) {
        Bytes wrong = message(GetParam().request, GetParam().payload);
        wrong.at(8) ^= difference;
        EXPECT_FALSE(nic::parse_message(wrong, GetParam().files));
    }
}

TEST_P(LegalMessage, IsRefusedWithAnotherNumberOfFiles) {
    const Bytes whole = message(GetParam().request, GetParam().payload);
    for (std::size_t files = 0; files <= nic::kMaxRegions; ++files) {
        EXPECT_EQ(nic::parse_message(whole, files).has_value(), files == GetParam().files) << files;
    }
}

TEST_P(LegalMessage, IsRefusedWithOtherHeaderFlags) {
    for (const std::uint32_t flags :
         {0U, 2U, 3U, kVersion | kReply, kVersion | 0x10U, kVersion | 0x80000000U, kNeedReply}) {
        EXPECT_FALSE(nic::parse_message(message(GetParam().request, GetParam().payload, flags),
                                        GetParam().files))
            << flags;
    }
}

TEST(VhostMessage, UnknownRequestsAreRefused) {
    // 0 and the gaps, the requests after the last one, and the largest number.
    for (const std::uint32_t request :
         {0U, 4U, 6U, 7U, 19U, 20U, 22U, 23U, 25U, 26U, 0xFFFFFFFFU}) {
        EXPECT_FALSE(nic::parse_message(message(request, {}), 0)) << request;
        EXPECT_FALSE(nic::parse_message(message(request, u64(0)), 0)) << request;
    }
}

struct Values {
    std::string name;
    std::uint32_t request = 0;
    Bytes legal;
    Bytes illegal;
    std::size_t files = 0;
};

class PayloadValue : public testing::TestWithParam<Values> {};

INSTANTIATE_TEST_SUITE_P(
    Limits, PayloadValue,
    testing::Values(
        Values{.name = "NumQueue", .request = 8, .legal = u32(8, 256), .illegal = u32(9, 256)},
        Values{
            .name = "NumLargest", .request = 8, .legal = u32(0, 32768), .illegal = u32(0, 65536)},
        Values{.name = "NumSmallest", .request = 8, .legal = u32(0, 1), .illegal = u32(0, 0)},
        Values{.name = "NumPowerOfTwo", .request = 8, .legal = u32(0, 4), .illegal = u32(0, 3)},
        Values{.name = "AddrQueue",
               .request = 9,
               .legal = join({u32(8, 0), u64(1, 2, 3, 0)}),
               .illegal = join({u32(9, 0), u64(1, 2, 3, 0)})},
        Values{.name = "AddrLogFlag",
               .request = 9,
               .legal = join({u32(0, 0), u64(1, 2, 3, 0)}),
               .illegal = join({u32(0, 1), u64(1, 2, 3, 0)})},
        Values{.name = "BaseQueue", .request = 10, .legal = u32(8, 0), .illegal = u32(9, 0)},
        Values{
            .name = "BaseIndex", .request = 10, .legal = u32(0, 65535), .illegal = u32(0, 65536)},
        Values{.name = "GetBaseQueue", .request = 11, .legal = u32(8, 0), .illegal = u32(9, 0)},
        Values{.name = "EnableQueue", .request = 18, .legal = u32(8, 1), .illegal = u32(9, 1)},
        Values{.name = "EnableValue", .request = 18, .legal = u32(0, 0), .illegal = u32(0, 2)},
        Values{.name = "KickQueue", .request = 12, .legal = u64(8), .illegal = u64(9), .files = 1},
        Values{.name = "CallQueue", .request = 13, .legal = u64(8), .illegal = u64(9), .files = 1},
        Values{.name = "ErrQueue", .request = 14, .legal = u64(8), .illegal = u64(9), .files = 1},
        Values{.name = "FileBits",
               .request = 13,
               .legal = u64(0x100),  // no descriptor
               .illegal = u64(0x200)},
        Values{.name = "RegionSize",
               .request = 5,
               .legal = one_region(0, 1),
               .illegal = one_region(0, 0),
               .files = 1},
        Values{.name = "RegionGuestEnd",
               .request = 5,
               .legal = one_region(0xFFFFFFFFFFFFF000, 0xFFF),
               .illegal = one_region(0xFFFFFFFFFFFFF000, 0x1000),
               .files = 1},
        Values{.name = "RegionUserEnd",
               .request = 5,
               .legal = one_region(0, 0xFFF, 0xFFFFFFFFFFFFF000),
               .illegal = one_region(0, 0x1000, 0xFFFFFFFFFFFFF000),
               .files = 1},
        Values{.name = "RegionFileEnd",
               .request = 5,
               .legal = one_region(0, 0xFFF, 0, 0xFFFFFFFFFFFFF000),
               .illegal = one_region(0, 0x1000, 0, 0xFFFFFFFFFFFFF000),
               .files = 1},
        Values{.name = "ConfigEnd",
               .request = 24,
               .legal = join({u32(23, 1, 0), Bytes(1)}),
               .illegal = join({u32(24, 1, 0), Bytes(1)})},
        Values{.name = "ConfigSize",
               .request = 24,
               .legal = join({u32(0, 24, 0), Bytes(24)}),
               .illegal = join({u32(0, 25, 0), Bytes(25)})},
        Values{.name = "ConfigWrap",
               .request = 24,
               .legal = join({u32(22, 2, 0), Bytes(2)}),
               .illegal = join({u32(0xFFFFFFFF, 2, 0), Bytes(2)})},
        Values{.name = "ConfigEmpty",
               .request = 24,
               .legal = join({u32(0, 1, 0), Bytes(1)}),
               .illegal = u32(0, 0, 0)}),
    [](const auto& test) { return test.param.name; });

TEST_P(PayloadValue, IsCheckedAtItsLimit) {
    const auto& [name, request, legal, illegal, files] = GetParam();
    // The file descriptor bit 0x100 changes how many descriptors belong to it.
    EXPECT_TRUE(nic::parse_message(message(request, legal), files));
    EXPECT_FALSE(nic::parse_message(message(request, illegal), files));
}

TEST(VhostMessage, MemoryTableHoldsOneToEightRegions) {
    for (std::uint32_t count = 0; count <= 9; ++count) {
        Bytes payload = u32(count, 0);
        for (std::uint64_t i = 0; i < count; ++i) {
            payload.append_range(u64(i * 0x1000, 0x1000, 0x7f0000000000 + (i * 0x1000), 0));
        }
        EXPECT_EQ(nic::parse_message(message(5, payload), count).has_value(),
                  count >= 1 && count <= 8)
            << count;
    }
}

TEST(VhostMessage, MemoryTableCountCannotReachBehindThePayload) {
    Bytes payload = one_region();
    payload.at(0) = 2;
    EXPECT_FALSE(nic::parse_message(message(5, payload), 2));
    // 32 times this count is 0 in 32-bit arithmetic.
    payload = join({u32(0x08000000, 0)});
    EXPECT_FALSE(nic::parse_message(message(5, payload), 0));
}

TEST(VhostMessage, FieldsHaveTheirProtocolOffsets) {
    const auto address =
        nic::parse_message(message(9, join({u32(3, 0), u64(0x1000, 0x2000, 0x3000, 0x4000)})), 0);
    ASSERT_TRUE(address);
    const auto& ring = std::get<nic::VringAddress>(address->body);
    EXPECT_EQ(ring.queue, 3);
    EXPECT_EQ(ring.descriptors, 0x1000);
    EXPECT_EQ(ring.used, 0x2000);
    EXPECT_EQ(ring.available, 0x3000);

    const auto table = nic::parse_message(message(5, one_region(1, 2, 3, 4)), 1);
    ASSERT_TRUE(table);
    const auto& region = std::get<std::vector<nic::MemoryRegion>>(table->body).at(0);
    EXPECT_EQ(region.guest_address, 1);
    EXPECT_EQ(region.size, 2);
    EXPECT_EQ(region.user_address, 3);
    EXPECT_EQ(region.file_offset, 4);

    const auto state = nic::parse_message(message(10, u32(3, 7)), 0);
    ASSERT_TRUE(state);
    EXPECT_EQ(std::get<nic::VringState>(state->body).queue, 3);
    EXPECT_EQ(std::get<nic::VringState>(state->body).value, 7);

    const auto config = nic::parse_message(message(24, join({u32(6, 2, 0), Bytes(2)})), 0);
    ASSERT_TRUE(config);
    EXPECT_EQ(std::get<nic::ConfigRange>(config->body).offset, 6);
    EXPECT_EQ(std::get<nic::ConfigRange>(config->body).size, 2);
}

TEST(VhostMessage, PayloadSizeHasALimit) {
    const auto announced = [](std::uint32_t size) {
        const Bytes header = u32(5, kVersion, size);
        return nic::payload_size(std::span{header}.first<12>());
    };
    // A memory table with eight regions is the longest message.
    EXPECT_EQ(announced(8 + (8 * 32)), 8 + (8 * 32));
    EXPECT_FALSE(announced(8 + (8 * 32) + 1));
    EXPECT_FALSE(announced(0xFFFFFFFF));
}

TEST(VhostMessage, RepliesHaveTheReplyFlag) {
    EXPECT_EQ(nic::make_reply(nic::Request{1}, std::uint64_t{0x0102030405060708}),
              join({u32(1, kVersion | kReply, 8), u64(0x0102030405060708)}));
    EXPECT_EQ(nic::make_reply(nic::Request{11}, nic::VringState{.queue = 8, .value = 5}),
              join({u32(11, kVersion | kReply, 8), u32(8, 5)}));
}

}  // namespace
