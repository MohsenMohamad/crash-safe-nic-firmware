#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "generator.hpp"
#include "host/checks/limits.hpp"
#include "host/checks/spec.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "tests/directed/stimuli.hpp"

// The stimuli of the frozen rows, held against docs/spec. These tests need no firmware
// and no device model, so they judge a stimulus before a row ever runs.
namespace {

namespace spec = nic::checks::spec;
using nic::Observed;
using nic::checks::full_slot;
using script::Generator;

constexpr std::array<std::uint32_t, 7> kChanging = {
    EVENT_FATAL, EVENT_HOST, EVENT_QUEUE, EVENT_CTRL, EVENT_TABLE, EVENT_MBOX, EVENT_LINK};

constexpr std::size_t kLengthAt = 8;
constexpr std::size_t kCrcAt = 16;

/// Little-endian.
std::uint32_t number(std::span<const std::uint8_t> bytes) {
    std::uint32_t value = 0;
    for (std::size_t i = bytes.size(); i > 0; --i) {
        value = (value << 8U) | bytes[i - 1];
    }
    return value;
}

/// CRC-32 of IEEE 802.3 over a message, with its own `crc` field as 0.
std::uint32_t crc_of(std::span<const std::uint8_t> message) {
    std::uint32_t crc = 0xFFFFFFFF;
    for (std::size_t i = 0; i < message.size(); ++i) {
        crc ^= i >= kCrcAt && i < kCrcAt + 4 ? 0U : message[i];
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1U) ^ ((crc & 1U) != 0 ? 0xEDB88320U : 0U);
        }
    }
    return ~crc;
}

/// The HELLO of docs/spec/management.md shows that `crc_of` is right.
TEST(Stimulus, TheCrcMatchesTheExampleOfTheSpecification) {
    constexpr std::array<std::uint8_t, 20> kHello = {1, 1, 0, 0, 0, 0, 0,    0,    0,    0,
                                                     0, 0, 0, 0, 0, 0, 0x93, 0x20, 0x50, 0xBD};
    EXPECT_EQ(crc_of(kHello), number(std::span{kHello}.subspan(kCrcAt, 4)));
}

/// Check 1 passes and check 2 does not, so stage 6 answers E_CRC and leaves the last
/// `seq`, the stored reply and the retained record alone (MBX-02).
TEST(Stimulus, TheRequestIsRejectedForItsCrcOnly) {
    const std::span request{directed::kDamagedRequest};
    ASSERT_TRUE(nic::checks::kRequestBytes.allow(request.size()));
    EXPECT_EQ(request.size(), 20 + number(request.subspan(kLengthAt, 2)));
    EXPECT_EQ(crc_of(request), 0x0FD59B8DU);
    EXPECT_NE(crc_of(request), number(request.subspan(kCrcAt, 4)));
}

/// No class above 6 exists, so the command returns ERR and changes nothing (CTL-01).
TEST(Stimulus, TheCommandIsUnknown) {
    EXPECT_TRUE(nic::checks::kCommandBytes.allow(directed::kUnknownCommand.size()));
    EXPECT_GT(directed::kUnknownCommand[0], 6);
}

/// The bits of docs/spec/host-interface.md, with those that HIF-03 asks for.
TEST(Stimulus, TheFeaturesAreOfferedAndSupported) {
    std::uint64_t offered = 0;
    for (const std::uint32_t bit : {5U, 16U, 17U, 18U, 19U, 22U, 23U, 32U, 53U, 60U}) {
        offered |= std::uint64_t{1} << bit;
    }
    EXPECT_EQ(directed::kAllFeatures, offered);
}

TEST(Stimulus, TheMisuseBitExists) { EXPECT_LT(directed::kMisuse, 1U << 5U); }

TEST(Stimulus, EachExpectedValueFollowsFromItsStimulus) {
    EXPECT_EQ(directed::change_of(EVENT_FATAL).value, directed::kMisuse);
    EXPECT_EQ(directed::change_of(EVENT_CTRL).value, full_slot(directed::kUnknownCommand.size()));
    EXPECT_EQ(directed::change_of(EVENT_MBOX).value, full_slot(directed::kDamagedRequest.size()));
}

TEST(Stimulus, EachExpectedValueIsPossible) {
    for (const std::uint32_t event : kChanging) {
        const directed::Change change = directed::change_of(event);
        const auto instead = nic::checks::possible_instead(
            change.address - REGISTER_BASE, change.value, spec::numbers(nic::Profile::primary));
        EXPECT_FALSE(instead) << spec::kEventNames.at(event) << ": " << instead.value_or("");
    }
}

/// The records of the self-tests change the same registers to the same values.
TEST(Stimulus, TheGeneratorChangesWhatTheRowsChange) {
    for (const std::uint32_t event : kChanging) {
        Generator g;
        g.clear_start();
        g.change(event);
        const directed::Change change = directed::change_of(event);
        EXPECT_TRUE(std::ranges::any_of(g.record().entries(), [&](const auto& entry) {
            return entry.kind == Observed::level && entry.address == change.address &&
                   entry.value == change.value;
        })) << spec::kEventNames.at(event);
    }
}

}  // namespace
