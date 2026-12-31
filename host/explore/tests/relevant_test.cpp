#include "host/explore/relevant.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

#include "host/checks/spec.hpp"
#include "host/explore/path.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"

namespace nic::explore {
namespace {

namespace spec = checks::spec;
using Kind = Event::Kind;

constexpr Event kFrame{.kind = Kind::frame, .queue = 0};
constexpr Event kIndex{
    .kind = Kind::finish, .queue = 0, .what = std::to_underlying(DmaStep::index)};
constexpr Event kData{.kind = Kind::finish, .queue = 0};
constexpr Event kReset{.kind = Kind::change, .queue = Event::kWholeCard};
constexpr Event kLoss{.kind = Kind::lose};

constexpr std::uint32_t queue(std::uint32_t number, std::uint32_t offset) {
    return spec::reg(REG_QUEUE_BASE + (number * REG_QUEUE_STRIDE) + offset);
}

struct Row {
    std::string_view name;
    Access access;
    Event event;
    std::uint32_t raised = 0;
    bool depends = false;
};
class Order : public testing::TestWithParam<Row> {};

TEST_P(Order, MattersOnlyIfOneSeesTheOther) {
    const Row& row = GetParam();
    EXPECT_EQ(depend(row.access, row.event, row.raised, spec::numbers(Profile::small)),
              row.depends);
}

constexpr std::uint32_t kQueue = spec::bit(EVENT_QUEUE);
constexpr std::uint32_t kTable = spec::bit(EVENT_TABLE);
constexpr std::uint32_t kHost = spec::bit(EVENT_HOST);

INSTANTIATE_TEST_SUITE_P(
    Each, Order,
    testing::Values(
        Row{"time", {.address = spec::reg(REG_TIME_US)}, kIndex, kQueue | kTable, false},
        Row{"trace", {.address = RETAINED_BASE, .write = true}, kIndex, kTable, false},
        Row{"loss", {.address = spec::reg(REG_TIME_US)}, kLoss, 0, false},
        Row{"command_of_the_queue",
            {.address = queue(0, REG_Q_CMD), .value = 2, .write = true},
            kData,
            0,
            true},
        Row{"command_of_another",
            {.address = queue(1, REG_Q_CMD), .value = 2, .write = true},
            kData,
            0,
            false},
        Row{"command_and_reset",
            {.address = queue(1, REG_Q_CMD), .value = 2, .write = true},
            kReset,
            kHost,
            true},
        Row{"state_that_stays", {.address = queue(0, REG_Q_STATE)}, kIndex, 0, false},
        Row{"state_that_changes", {.address = queue(0, REG_Q_STATE)}, kIndex, kQueue, true},
        Row{"young", {.address = queue(0, REG_Q_AGE_US), .value = 900}, kIndex, 0, false},
        Row{"stuck", {.address = queue(0, REG_Q_AGE_US), .value = 20'500}, kIndex, 0, true},
        Row{"pending_read", {.address = spec::reg(REG_EV_PENDING)}, kIndex, kTable, true},
        Row{"pending_already",
            {.address = spec::reg(REG_EV_PENDING), .value = kTable},
            kIndex,
            kTable,
            false},
        Row{"pending_cleared",
            {.address = spec::reg(REG_EV_PENDING), .value = kTable, .write = true},
            kIndex,
            kTable,
            true},
        Row{"other_bit_cleared",
            {.address = spec::reg(REG_EV_PENDING), .value = kQueue, .write = true},
            kIndex,
            kTable,
            false},
        Row{"commit_and_frame",
            {.address = spec::reg(REG_TBL_CTL), .value = 2, .write = true},
            kFrame,
            0,
            true},
        Row{"commit_and_data",
            {.address = spec::reg(REG_TBL_CTL), .value = 2, .write = true},
            kData,
            0,
            false},
        Row{"end_of_the_reset",
            {.address = spec::reg(REG_RESET_DONE), .value = 1, .write = true},
            kReset,
            kHost,
            true},
        Row{"unknown", {.address = spec::reg(0xFFC)}, kFrame, 0, true}),
    [](const auto& test) { return std::string{test.param.name}; });

TEST(TwoEvents, DependOnEachOtherInOneQueue) {
    EXPECT_TRUE(depend(kFrame, kData));
    EXPECT_FALSE(depend(kFrame, Event{.kind = Kind::send, .queue = 1}));
    EXPECT_TRUE(depend(kReset, kData));
    EXPECT_TRUE(depend(kData, kLoss));
}

}  // namespace
}  // namespace nic::explore
