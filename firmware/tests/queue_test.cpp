// START of the queues: docs/spec/firmware.md, "Queue reconciler", QRC-01 and QRC-04, and
// HIF-03.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

#include "firmware/tests/commands.hpp"
#include "firmware/tests/queue_fixture.hpp"
#include "firmware/tests/scripted_device.hpp"
#include "interface/registers.h"

namespace {

constexpr std::uint32_t pass_time = 25'000;
constexpr std::uint64_t version_1 = 1ULL << 32U;

class Queues : public QueueTest {
  public:
    Queues() : QueueTest(pass_time) {}
};

std::vector<Access> start_of(std::uint32_t queue, std::uint32_t rate) {
    return writes_of(queue, {command::start}, rate);
}

std::vector<Access> record_of_start(std::uint32_t queue, std::uint32_t number) {
    return record_of(number, pass_time, queue, command::start);
}

TEST_F(Queues, DriverOkStartsEveryQueueInOneHostPass) {
    enable_all_silently();
    device.set_driver_ok();
    std::vector<Access> expected = {
        reads(REG_EV_PENDING, 1U << EVENT_HOST),
        reads(REG_TIME_US, pass_time),
        writes(REG_EV_PENDING, 1U << EVENT_HOST),
        writes_retained(0x1020, pass_time),
        writes_retained(0x1024, 0x0001FF02),
        writes_retained(0x0FFC, 5),
        reads(REG_HOST_STATE, 2),
        reads(REG_FEAT_DRIVER_LOW, 0x00CF0020),
        reads(REG_FEAT_DRIVER_HIGH, 0x10200001),
        reads(REG_LINK_RATE, 10'000'000),
    };
    for (std::uint32_t queue = 0; queue < 9; queue++) {
        expected.push_back(reads_queue(queue, REG_Q_STATE, 0));
        expected.push_back(reads_queue(queue, REG_Q_HOST, 1));
        expected.append_range(start_of(queue, 9'765));
        expected.append_range(record_of_start(queue, 5 + queue));
    }
    expected.push_back(writes(REG_WDOG_FEED, 1));
    EXPECT_EQ(pass(), expected);
    EXPECT_EQ(expected.size(), 73U);
    for (std::uint32_t queue = 0; queue < 9; queue++) {
        EXPECT_EQ(device.queue_reg(queue, REG_Q_STATE), 1U);
    }

    // The QUEUE pass that follows reads RUN and has nothing to do.
    EXPECT_TRUE(queue_writes(pass()).empty());
    EXPECT_EQ(device.pass(), false);
    EXPECT_EQ(device.reg(REG_ERR_STICKY), 0U);
}

TEST_F(Queues, AQueuePassStartsTheServedQueuesOnly) {
    device.set_driver_ok();
    device.settle();  // Nothing is host-enabled yet.
    device.take_accesses();
    enable_silently(2);
    device.enable_queue(1);
    device.enable_queue(control);
    std::vector<Access> expected = {
        reads(REG_EV_PENDING, 1U << EVENT_QUEUE),
        reads(REG_TIME_US, pass_time),
        reads(REG_QUEUE_PENDING, 0x102),
        writes(REG_QUEUE_PENDING, 0x102),
        reads(REG_HOST_STATE, 2),
        reads(REG_FEAT_DRIVER_LOW, 0x00CF0020),
        reads(REG_FEAT_DRIVER_HIGH, 0x10200001),
        reads(REG_LINK_RATE, 10'000'000),
    };
    std::uint32_t number = 5;  // DRIVER_OK left a record of HOST.
    for (const std::uint32_t queue : {1U, control}) {
        expected.push_back(reads_queue(queue, REG_Q_STATE, 0));
        expected.push_back(reads_queue(queue, REG_Q_HOST, 1));
        expected.append_range(start_of(queue, 9'765));
        expected.append_range(record_of_start(queue, number++));
    }
    expected.push_back(writes(REG_WDOG_FEED, 1));
    EXPECT_EQ(pass(), expected);
}

// docs/spec/firmware.md: START on queue 1 at 25,000 µs gives a8 61 00 00 03 01 01 00.
TEST_F(Queues, ARecordNamesItsQueue) {
    device.set_driver_ok();
    device.enable_queue(1);
    device.settle();
    EXPECT_EQ(device.retained(0x1028), 0x000061A8U);
    EXPECT_EQ(device.retained(0x102C), 0x00010103U);
}

TEST_F(Queues, AQueueThatTheHostHasNotEnabledStaysDisabled) {
    enable_all_silently();
    device.queue_reg(4, REG_Q_HOST) = 0;
    device.queue_reg(5, REG_Q_HOST) = 0;
    device.set_driver_ok();
    device.settle();
    for (std::uint32_t queue = 0; queue < 9; queue++) {
        const bool runs = queue != 4 && queue != 5;
        EXPECT_EQ(device.queue_reg(queue, REG_Q_STATE), runs ? 1U : 0U) << queue;
        // SYS-03: a rate is written with a START only.
        EXPECT_EQ(device.queue_reg(queue, REG_Q_RATE), runs && queue % 2 == 1 ? 9'765U : 0U);
    }
    EXPECT_EQ(device.reg(REG_ERR_STICKY), 0U);

    device.enable_queue(4);
    device.settle();
    EXPECT_EQ(device.queue_reg(4, REG_Q_STATE), 1U);
}

TEST_F(Queues, NothingStartsBeforeDriverOk) {
    for (std::uint32_t queue = 0; queue < 9; queue++) {
        device.enable_queue(queue);
    }
    device.settle();
    EXPECT_TRUE(queue_writes(device.take_accesses()).empty());
    device.set_driver_ok();
    device.settle();
    EXPECT_EQ(device.queue_reg(control, REG_Q_STATE), 1U);
}

// HIF-03, each of the three features and a legal neighbor that leaves out another one.
TEST(QueuesAndFeatures, ADriverWithoutARequiredFeatureGetsNoQueue) {
    struct Case {
        std::uint64_t features;
        bool runs;
    };
    for (const auto& [features, runs] :
         {Case{.features = offered & ~version_1, .runs = false},
          Case{.features = offered & ~ctrl_vq, .runs = false},
          Case{.features = offered & ~mq, .runs = false}, Case{.features = 0, .runs = false},
          Case{.features = offered & ~rss, .runs = true},
          Case{.features = offered & ~ctrl_vlan, .runs = true},
          Case{.features = version_1 | ctrl_vq | mq, .runs = true}}) {
        SCOPED_TRACE(testing::Message() << std::hex << features);
        for (const bool enabled_last : {false, true}) {
            ScriptedDevice device;
            device.negotiate(features);
            ASSERT_TRUE(device.start());
            device.settle();
            device.take_accesses();
            // Once the HOST pass decides, once the QUEUE pass.
            if (enabled_last) {
                device.set_driver_ok();
                device.settle();
                device.enable_queue(1);
            } else {
                device.enable_queue(1);
                device.settle();
                device.set_driver_ok();
            }
            device.settle();
            EXPECT_EQ(queue_writes(device.take_accesses()),
                      runs ? start_of(1, 9'765) : std::vector<Access>{});
            EXPECT_EQ(device.queue_reg(1, REG_Q_STATE), runs ? 1U : 0U);
        }
    }
}

// f = floor(C / 1,024). 1,048,575 / 1,024 is 1,023.999.
TEST(QueuesAndRates, TheRateFollowsTheLinkRate) {
    for (const auto& [link_rate, rate] : {std::pair{10'000'000U, 9'765U},
                                          {1'000'000U, 976U},
                                          {1'048'575U, 1'023U},
                                          {1'048'576U, 1'024U},
                                          {4'294'967'295U, 4'194'303U}}) {
        ScriptedDevice device;
        device.negotiate(offered);
        device.reg(REG_LINK_RATE) = link_rate;
        ASSERT_TRUE(device.start());
        device.settle();
        device.take_accesses();
        device.enable_queue(7);
        device.set_driver_ok();
        device.settle();
        EXPECT_EQ(queue_writes(device.take_accesses()), start_of(7, rate)) << link_rate;
    }
}

// The column RESET_REQ decides alone. Queue 8 keeps the reset from ending.
TEST_F(Queues, NothingStartsWhileAResetIsRequested) {
    enable_all_silently();
    device.set_in_flight(control);
    device.set_queue_state(control, state::aborting);
    device.reg(REG_HOST_STATE) = 3;
    device.raise(EVENT_HOST);
    device.settle();
    EXPECT_TRUE(queue_writes(device.take_accesses()).empty());
}

// R11, the reset first: the command is illegal and changes nothing.
TEST_F(Queues, AStartThatMeetsAResetIsRefusedAndTheResetGoesOn) {
    device.enable_queue(0);
    device.set_driver_ok();
    device.after_access([this](const Access& access) {
        if (access == reads_queue(0, REG_Q_HOST, 1)) {
            device.after_access(nullptr);
            device.request_reset();
        }
    });
    EXPECT_EQ(queue_writes(pass()), start_of(0, 0));
    EXPECT_EQ(device.queue_reg(0, REG_Q_STATE), 0U);
    EXPECT_EQ(device.reg(REG_ERR_STICKY), 1U);

    // FATAL clears the bit. No other queue command follows.
    const std::vector<Access> fatal = pass();
    EXPECT_NE(std::ranges::find(fatal, writes(REG_ERR_STICKY, 1)), fatal.end());
    device.settle();
    EXPECT_TRUE(queue_writes(device.take_accesses()).empty());
    EXPECT_EQ(device.reg(REG_ERR_STICKY), 0U);
    EXPECT_EQ(device.resets(), 1);
}

// R11, the command first: accepted, and the reset takes the queue back.
TEST_F(Queues, AStartBeforeAResetIsAccepted) {
    device.enable_queue(0);
    device.set_driver_ok();
    device.after_access([this](const Access& access) {
        if (access == writes_queue(0, REG_Q_CMD, command::start)) {
            device.after_access(nullptr);
            device.request_reset();
        }
    });
    EXPECT_EQ(settle(), writes_of(0, {command::start, command::abort, command::release}));
    EXPECT_EQ(device.reg(REG_ERR_STICKY), 0U);
    EXPECT_EQ(device.resets(), 1);
}

// R13: the host takes the queue back between the read and the command.
TEST_F(Queues, AStartThatMeetsADisableIsRefusedAndNotRepeated) {
    device.enable_queue(0);
    device.set_driver_ok();
    device.after_access([this](const Access& access) {
        if (access == reads_queue(0, REG_Q_HOST, 1)) {
            device.after_access(nullptr);
            device.enable_queue(0, false);
        }
    });
    EXPECT_EQ(queue_writes(pass()), start_of(0, 0));
    EXPECT_EQ(device.reg(REG_ERR_STICKY), 1U);
    device.settle();
    EXPECT_TRUE(queue_writes(device.take_accesses()).empty());
    EXPECT_EQ(device.reg(REG_ERR_STICKY), 0U);

    device.enable_queue(0);
    device.settle();
    EXPECT_EQ(device.queue_reg(0, REG_Q_STATE), 1U);
}

// FEAT_DRIVER changes when DRIVER_OK rises, so it is read behind HOST_STATE.
TEST_F(Queues, TheFeaturesAreThoseOfTheDriverThatIsReady) {
    device.negotiate(offered & ~mq);  // Of the driver before.
    device.enable_queue(0);
    device.after_access([this](const Access& access) {
        if (access == writes(REG_QUEUE_PENDING, 1)) {
            device.after_access(nullptr);
            device.negotiate(offered);
            device.set_driver_ok();
        }
    });
    device.settle();
    EXPECT_EQ(device.queue_reg(0, REG_Q_STATE), 1U);
    EXPECT_EQ(device.reg(REG_ERR_STICKY), 0U);
}

// What a HOST pass reads of a queue is no service of QUEUE. The sweep still finds a
// queue whose own event was lost.
TEST_F(Queues, AHostPassDoesNotServeTheQueues) {
    enable_silently(6);
    device.raise(EVENT_HOST);
    EXPECT_EQ(device.settle(), 1);
    device.raise(EVENT_TIMER);
    EXPECT_EQ(device.settle(), 2);
}

TEST_F(Queues, AQueuePassDoesNotServeTheHost) {
    device.enable_queue(0);
    device.reg(REG_HOST_STATE) = 2;  // The event of DRIVER_OK is lost.
    EXPECT_EQ(device.settle(), 2);   // START, and the QUEUE pass that reads RUN.
    device.raise(EVENT_TIMER);
    EXPECT_EQ(device.settle(), 2);
}

// SYS-03: the next CPU start finds the queues in RUN and leaves them alone.
TEST_F(Queues, ACpuRestartGivesNoCommandToARunningQueue) {
    enable_all_silently();
    device.set_driver_ok();
    device.settle();
    device.take_accesses();
    ASSERT_TRUE(device.start());
    device.settle();
    EXPECT_TRUE(queue_writes(device.take_accesses()).empty());
}

TEST(QueuesSmallProfile, StartsItsFiveQueuesAtItsOwnRate) {
    ScriptedDevice device(ScriptedDevice::small);
    device.negotiate(offered);
    device.reg(REG_LINK_RATE) = 1'000'000;
    ASSERT_TRUE(device.start());
    device.settle();
    device.take_accesses();
    for (std::uint32_t queue = 0; queue < 9; queue++) {
        device.queue_reg(queue, REG_Q_HOST) = 1;
    }
    device.set_driver_ok();
    device.settle();
    std::vector<Access> expected;
    for (std::uint32_t queue = 0; queue < 5; queue++) {
        expected.append_range(start_of(queue, 976));
    }
    EXPECT_EQ(queue_writes(device.take_accesses()), expected);
}

// The CPU stops after each access of the passes that start nine queues.
TEST(RestartInStart, AfterEachAccess) {
    std::size_t stops = 0;
    for (std::size_t accesses = 1;; accesses++) {
        SCOPED_TRACE(accesses);
        ScriptedDevice device;
        device.negotiate(offered);
        ASSERT_TRUE(device.start());
        device.settle();
        for (std::uint32_t queue = 0; queue < 9; queue++) {
            device.enable_queue(queue);
        }
        device.set_driver_ok();
        device.stop_after(accesses);
        if (device.pass()) {
            break;
        }
        stops++;
        ASSERT_TRUE(device.start(0x3C));
        device.settle();
        for (std::uint32_t queue = 0; queue < 9; queue++) {
            EXPECT_EQ(device.queue_reg(queue, REG_Q_STATE), 1U) << queue;
            EXPECT_EQ(device.queue_reg(queue, REG_Q_RATE), queue % 2 == 1 ? 9'765U : 0U);
        }
        // No queue got a second START.
        EXPECT_EQ(device.reg(REG_ERR_STICKY), 0U);
        EXPECT_EQ(device.reg(REG_EV_PENDING), 0U);
    }
    EXPECT_EQ(stops, 73U);
}

}  // namespace
