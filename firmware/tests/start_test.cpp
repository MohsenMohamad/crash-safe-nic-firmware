// The start sequence, docs/spec/firmware.md, "Start", steps 1 to 4 and 6.

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "firmware/tests/scripted_device.hpp"
#include "interface/registers.h"

namespace {

constexpr std::uint32_t trace_magic = 0x54524143;

// Everything behind the repair of the trace header, which held `count` records.
std::vector<Access> rest_of_start(std::uint32_t time, std::uint32_t cause, std::uint32_t count) {
    const std::uint32_t record = 0x1000 + (count % 256 * 8);
    return {
        reads(REG_START_CAUSE, cause),
        writes_retained(record, time),
        writes_retained(record + 4, 0x0000FF01 | cause << 16U),
        writes_retained(0x0FFC, count + 1),
        writes(REG_FEAT_OFFER_LOW, 0x00CF0020),
        writes(REG_FEAT_OFFER_HIGH, 0x10200001),
        writes(REG_TIMER_CMP, time + 10'000),
        writes(REG_TIMER_ON, 1),
        writes(REG_FW_STATE, 1),
    };
}

std::vector<Access> joined(std::vector<Access> first, const std::vector<Access>& second) {
    first.insert(first.end(), second.begin(), second.end());
    return first;
}

TEST(Start, RepairsTheTraceHeaderAfterPowerOn) {
    ScriptedDevice device;
    device.set_time(25'000);
    ASSERT_TRUE(device.start());
    const std::vector<Access> expected = {
        reads(REG_HW_ID, 0x4E494331),         reads(REG_HW_CAPS, ScriptedDevice::primary),
        reads(REG_TIME_US, 25'000),           reads_retained(0x0FF8, 0xDEADBEEF),
        writes_retained(0x0FFC, 0),  // First the count, then the magic.
        writes_retained(0x0FF8, trace_magic), reads_retained(0x0FFC, 0),
    };
    EXPECT_EQ(device.take_accesses(), joined(expected, rest_of_start(25'000, 0, 0)));
}

TEST(Start, ContinuesAValidTrace) {
    // The last count before the wrap of the ring, and the last before 2^32.
    for (const std::uint32_t count : {7U, 255U, 256U, 0xFFFFFFFFU}) {
        ScriptedDevice device;
        device.retained(0x0FF8) = trace_magic;
        device.retained(0x0FFC) = count;
        device.reg(REG_START_CAUSE) = 1;
        device.set_time(0xFFFFFF00);
        ASSERT_TRUE(device.start());
        const std::vector<Access> expected = {
            reads(REG_HW_ID, 0x4E494331),   reads(REG_HW_CAPS, ScriptedDevice::primary),
            reads(REG_TIME_US, 0xFFFFFF00), reads_retained(0x0FF8, trace_magic),
            reads_retained(0x0FFC, count),
        };
        EXPECT_EQ(device.take_accesses(), joined(expected, rest_of_start(0xFFFFFF00, 1, count)));
    }
}

TEST(Start, WritesEveryByteOfTheStateWhateverWasThere) {
    ScriptedDevice device;
    ASSERT_TRUE(device.start(0x00));
    const std::string reference = state_bytes();
    // The second start finds a valid trace header, so the count is set back.
    for (const std::uint8_t pattern : std::to_array<std::uint8_t>({0xFF, 0x5A, 0xA5, 0x01})) {
        device.retained(0x0FFC) = 0;
        ASSERT_TRUE(device.start(pattern));
        EXPECT_EQ(state_bytes(), reference) << "pattern " << int{pattern};
    }
}

struct Hardware {
    std::uint32_t identity;
    std::uint32_t capabilities;
};

class UnknownHardware : public testing::TestWithParam<Hardware> {};

TEST_P(UnknownHardware, GetsNoWriteButTheFailureAndTheWatchdog) {
    ScriptedDevice device;
    device.reg(REG_HW_ID) = GetParam().identity;
    device.reg(REG_HW_CAPS) = GetParam().capabilities;
    ASSERT_TRUE(device.start());
    const std::vector<Access> start = {
        reads(REG_HW_ID, GetParam().identity),
        reads(REG_HW_CAPS, GetParam().capabilities),
        writes(REG_FW_STATE, 2),
    };
    EXPECT_EQ(device.take_accesses(), start);
    // LOP-06 does not apply, so the age of the sweep does not matter.
    for (const std::uint32_t time : {0U, 49'999U, 50'000U, 1'000'000U}) {
        device.set_time(time);
        EXPECT_EQ(device.pass(), false);
        const std::vector<Access> accesses = device.take_accesses();
        ASSERT_EQ(accesses.size(), 1U);
        EXPECT_EQ(accesses[0].kind, 'W');
        EXPECT_EQ(accesses[0].address, address_of(REG_WDOG_FEED));
    }
}

INSTANTIATE_TEST_SUITE_P(
    Start, UnknownHardware,
    testing::Values(Hardware{.identity = 0x4E494332, .capabilities = ScriptedDevice::primary},
                    Hardware{.identity = 0x4E494331, .capabilities = 0x20100204},
                    Hardware{.identity = 0x4E494331, .capabilities = 0x20100100},
                    Hardware{.identity = 0x4E494331, .capabilities = 0x20100105},
                    Hardware{.identity = 0x4E494331, .capabilities = 0x20110104},
                    Hardware{.identity = 0x4E494331, .capabilities = 0x21100104}));

// The largest sizes are those of the primary profile, and no limit is below them.
TEST(Start, AcceptsEverySizeThatTheAddressMapHasRoomFor) {
    for (const std::uint32_t capabilities : {0x20100101U, 0x00000104U, 0x20000103U, 0x00100102U}) {
        ScriptedDevice device(capabilities);
        ASSERT_TRUE(device.start());
        EXPECT_EQ(device.reg(REG_FW_STATE), 1U) << std::hex << capabilities;
    }
}

}  // namespace
