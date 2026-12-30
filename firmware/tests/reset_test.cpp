// The steps of the host reset behind the last queue command: docs/spec/firmware.md, "Host reset",
// HRS-01 and HRS-02.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "firmware/tests/commands.hpp"
#include "firmware/tests/scripted_device.hpp"
#include "interface/registers.h"
#include "interface/settings.h"

namespace {

constexpr std::uint32_t pass_time = 3'000;
constexpr std::uint32_t period = 10'000;

// The writes of the reset step, in the order of HRS-01.
constexpr Access begin{.kind = 'W', .address = address_of(REG_TBL_CTL), .value = 1};
constexpr Access commit{.kind = 'W', .address = address_of(REG_TBL_CTL), .value = 2};
constexpr Access defaults{.kind = 'W', .address = address_of(REG_TBL_CTL), .value = 3};
constexpr Access reset_done{.kind = 'W', .address = address_of(REG_RESET_DONE), .value = 1};

// An idle firmware with the commands of a driver negotiated. The start left the records
// of itself, FATAL, HOST and LINK, so the next one is number 4.
class Reset : public testing::Test {
  public:
    Reset() {
        device.negotiate(offered);
        EXPECT_TRUE(device.start());
        device.settle();
        device.set_time(pass_time);
        device.take_accesses();
    }

    std::vector<Access> pass() {
        device.take_accesses();
        EXPECT_EQ(device.pass(), true);
        return device.take_accesses();
    }

    // The writes to TBL_CTL, RESET_DONE and CC_DONE until the firmware is idle.
    std::vector<Access> settle() {
        device.take_accesses();
        device.settle();
        return steps(device.take_accesses());
    }

    static std::vector<Access> steps(std::span<const Access> accesses) {
        std::vector<Access> steps;
        std::ranges::copy_if(accesses, std::back_inserter(steps), [](const Access& access) {
            return access.kind == 'W' && (access.address == address_of(REG_TBL_CTL) ||
                                          access.address == address_of(REG_RESET_DONE) ||
                                          access.address == address_of(REG_CC_DONE));
        });
        return steps;
    }

    // An older packet holds its generation.
    void hold_old_generation() { device.reg(REG_TBL_OLDEST) = device.reg(REG_TBL_GEN) - 1; }

    void lose(std::uint32_t event) { device.reg(REG_EV_PENDING) &= ~(1U << event); }

    ScriptedDevice device;
};

// The reset values, with the MAC address that was there.
Bank reset_values(const Bank& before) {
    Bank bank = before;
    for (auto& [offset, word] : bank) {
        word = 0;
    }
    bank[SET_PAIRS] = 1;
    bank[SET_MAC_LOW] = before.at(SET_MAC_LOW);
    bank[SET_MAC_HIGH] = before.at(SET_MAC_HIGH);
    return bank;
}

TEST_F(Reset, OfDisabledQueuesEndsInOneHostPass) {
    const Bank before = device.settings();
    // VHU-05: the queues may be host-enabled already. A reset still starts none.
    for (std::uint32_t queue = 0; queue < 9; queue++) {
        device.queue_reg(queue, REG_Q_HOST) = 1;
    }
    device.request_reset();
    std::vector<Access> expected = {
        reads(REG_EV_PENDING, 1U << EVENT_HOST),
        reads(REG_TIME_US, pass_time),
        writes(REG_EV_PENDING, 1U << EVENT_HOST),
        writes_retained(0x1020, pass_time),
        writes_retained(0x1024, 0x0001FF02),
        writes_retained(0x0FFC, 5),
        reads(REG_HOST_STATE, 1),
    };
    for (std::uint32_t queue = 0; queue < 9; queue++) {
        expected.push_back(reads_queue(queue, REG_Q_STATE, 0));
        expected.push_back(reads_queue(queue, REG_Q_HOST, 1));
    }
    expected.push_back(reads(REG_TBL_OLDEST, 0));
    expected.push_back(reads(REG_TBL_GEN, 0));
    for (std::uint32_t queue = 0; queue < 9; queue++) {
        expected.push_back(reads_queue(queue, REG_Q_STATE, 0));
    }
    expected.append_range(std::vector<Access>{
        begin,
        defaults,
        commit,
        reads(REG_TBL_OLDEST, 1),
        reads(REG_TBL_GEN, 1),
        reset_done,
        writes_retained(0x1028, pass_time),
        writes_retained(0x102C, 0x0000FF06),
        writes_retained(0x0FFC, 6),
        writes(REG_WDOG_FEED, 1),
    });
    EXPECT_EQ(pass(), expected);
    EXPECT_EQ(device.settings(), reset_values(before));
    EXPECT_EQ(device.resets(), 1);

    // RESET_REQ fell, which is a change of HOST_STATE. That pass finds nothing to do.
    EXPECT_TRUE(steps(pass()).empty());
    EXPECT_EQ(device.pass(), false);
    EXPECT_EQ(device.reg(REG_ERR_STICKY), 0U);
}

TEST_F(Reset, DoesNotEndWhileAQueueIsNotDisabled) {
    for (const std::uint32_t queue : {0U, 3U, 8U}) {
        SCOPED_TRACE(queue);
        const int resets = device.resets();
        device.set_in_flight(queue);
        device.set_queue_state(queue, 3);
        device.request_reset();
        EXPECT_TRUE(settle().empty());
        EXPECT_EQ(device.resets(), resets);
        // Its own event continues the reset. The QUEUE pass counts its own RELEASE.
        device.finish_dma(queue);
        EXPECT_EQ(steps(pass()), (std::vector{begin, defaults, commit, reset_done}));
        EXPECT_EQ(device.resets(), resets + 1);
        device.settle();
    }
}

TEST_F(Reset, EachRequestCommitsItsOwnDefaults) {
    for (int request = 1; request <= 3; request++) {
        device.settings()[SET_PAIRS] = 4;
        device.request_reset();
        EXPECT_EQ(settle(), (std::vector{begin, defaults, commit, reset_done}));
        EXPECT_EQ(device.resets(), request);
        EXPECT_EQ(device.settings().at(SET_PAIRS), 1U);
    }
}

// The next request can come right behind RESET_DONE, before any other pass.
TEST_F(Reset, TheNextRequestMayFollowAtOnce) {
    device.after_access([this](const Access& access) {
        if (access == reset_done) {
            device.after_access(nullptr);
            device.settings()[SET_PAIRS] = 4;
            device.request_reset();
        }
    });
    device.request_reset();
    EXPECT_EQ(settle(), (std::vector{begin, defaults, commit, reset_done,  //
                                     begin, defaults, commit, reset_done}));
    EXPECT_EQ(device.resets(), 2);
    EXPECT_EQ(device.settings().at(SET_PAIRS), 1U);
}

// Before BEGIN and after COMMIT, once with the TABLE event and once with the sweep.
TEST_F(Reset, WaitsForOldGenerations) {
    std::uint32_t time = 0;
    for (const bool is_event_lost : {false, true}) {
        SCOPED_TRACE(is_event_lost);
        const auto continue_reset = [&] {
            device.release();
            if (is_event_lost) {
                lose(EVENT_TABLE);
                EXPECT_EQ(device.pass(), false);
                time += period;
                device.set_time(time);
                device.raise(EVENT_TIMER);
            }
        };
        const int resets = device.resets();
        hold_old_generation();
        device.request_reset();
        EXPECT_TRUE(settle().empty());

        // A new packet holds the present generation when the old one ends.
        continue_reset();
        device.hold();
        EXPECT_EQ(settle(), (std::vector{begin, defaults, commit}));
        EXPECT_EQ(device.resets(), resets);

        continue_reset();
        EXPECT_EQ(settle(), std::vector{reset_done});
        EXPECT_EQ(device.resets(), resets + 1);
        EXPECT_EQ(device.reg(REG_ERR_STICKY), 0U);

        // The wait is over. A later end of a packet starts no second reset.
        device.raise(EVENT_TABLE);
        EXPECT_TRUE(settle().empty());
    }
}

// The reset step in a TABLE pass is a part of the service of TABLE. What it read last is
// what the sweep expects when a HOST pass has ended the reset.
TEST_F(Reset, LeavesTheLevelThatTheTablePassReadLast) {
    hold_old_generation();
    device.request_reset();
    device.settle();
    device.release();
    device.hold();
    EXPECT_EQ(steps(pass()), (std::vector{begin, defaults, commit}));
    device.release();
    lose(EVENT_TABLE);  // The one of COMMIT and the one of the packet.
    device.raise(EVENT_HOST);
    EXPECT_EQ(settle(), std::vector{reset_done});
    device.raise(EVENT_TIMER);
    device.set_time(period);
    EXPECT_EQ(device.settle(), 2);  // The sweep, and the TABLE pass that was lost.
}

// As long as it waits, the sweep finds nothing to do, whatever TABLE read last.
TEST_F(Reset, AWaitIsNoLostEvent) {
    hold_old_generation();
    device.request_reset();
    device.settle();
    for (const bool table_served : {false, true}) {
        if (table_served) {
            device.raise(EVENT_TABLE);
            EXPECT_EQ(device.settle(), 1);
        }
        device.raise(EVENT_TIMER);
        device.set_time(table_served ? 2 * period : period);
        EXPECT_EQ(device.settle(), 1);
    }
}

// Without a reset, a TABLE pass has no reset step.
TEST_F(Reset, IsNotStartedByATablePass) {
    device.raise(EVENT_TABLE);
    EXPECT_EQ(pass().size(), 6U);
}

// A queue pass and a host pass may both find the request. Only one of them commits.
TEST_F(Reset, IsNotRepeatedByAnotherPassWhileItWaits) {
    device.hold();
    device.request_reset();
    EXPECT_EQ(settle(), (std::vector{begin, defaults, commit}));
    device.raise_queue(2);
    device.raise(EVENT_HOST);
    EXPECT_TRUE(settle().empty());
    device.release();
    EXPECT_EQ(settle(), std::vector{reset_done});
}

// The order of a TABLE pass: the waiting command, then the reset step (HRS-01). Only this
// device lets a command wait while every queue is DISABLED. A fetched one cannot.
TEST_F(Reset, AWaitingCommandGoesFirst) {
    for (const bool after_commit : {false, true}) {
        SCOPED_TRACE(after_commit);
        if (after_commit) {
            device.hold();
        } else {
            hold_old_generation();
        }
        device.post(vq_pairs(3));
        device.settle();
        const std::uint32_t number = device.reg(REG_CC_SEQ);
        device.request_reset();
        EXPECT_TRUE(settle().empty());

        device.release();
        std::vector<Access> expected;
        if (!after_commit) {
            expected = {begin, commit};
        }
        expected.append_range(std::vector{writes(REG_CC_DONE, number),  //
                                          begin, defaults, commit, reset_done});
        EXPECT_EQ(settle(), expected);
        EXPECT_EQ(device.settings().at(SET_PAIRS), 1U);
        EXPECT_EQ(device.reg(REG_ERR_STICKY), 0U);
    }
}

// The packet ends right after the command has read the generations. The same pass must
// not go on with the reset, or the command would commit behind the defaults.
TEST_F(Reset, DoesNotOvertakeACommandThatStillWaits) {
    hold_old_generation();
    device.post(vq_pairs(3));
    device.settle();
    const std::uint32_t number = device.reg(REG_CC_SEQ);
    device.request_reset();
    device.settle();
    device.raise(EVENT_TABLE);
    device.after_access([this](const Access& access) {
        if (access.address == address_of(REG_TBL_GEN)) {
            device.after_access(nullptr);
            device.release();
        }
    });
    EXPECT_TRUE(steps(pass()).empty());
    EXPECT_EQ(settle(), (std::vector{begin, commit, writes(REG_CC_DONE, number),  //
                                     begin, defaults, commit, reset_done}));
    EXPECT_EQ(device.settings().at(SET_PAIRS), 1U);
}

// CCX-03: the slot was emptied, so the command is dropped and only the reset commits.
TEST_F(Reset, FollowsACommandThatIsDropped) {
    hold_old_generation();
    device.post(vq_pairs(3));
    device.settle();
    device.reg(REG_CC_STATE) = 0;
    device.raise(EVENT_CTRL);
    device.request_reset();
    EXPECT_TRUE(settle().empty());
    device.release();
    EXPECT_EQ(settle(), (std::vector{begin, defaults, commit, reset_done}));
    EXPECT_TRUE(device.statuses().empty());
}

// HIF-03 is about queues. The reset of a refused driver works as any other.
TEST_F(Reset, NeedsNoFeature) {
    device.negotiate(0);
    device.request_reset();
    EXPECT_EQ(settle(), (std::vector{begin, defaults, commit, reset_done}));
}

// Reset, then the next driver: its queues start with the reset values in place.
TEST_F(Reset, IsFollowedByAStart) {
    device.request_reset();
    device.settle();
    device.enable_queue(8);
    device.set_driver_ok();
    device.settle();
    EXPECT_EQ(device.queue_reg(8, REG_Q_STATE), 1U);
}

// Runs until idle, lets the packets end, and runs again. Returns false if the CPU stopped.
bool finish(ScriptedDevice& device) {
    for (const bool released : {false, true}) {
        if (released) {
            device.release();
        }
        std::optional<bool> ran_handler = true;
        while (ran_handler == true) {
            ran_handler = device.pass();
        }
        if (!ran_handler) {
            return false;
        }
    }
    return true;
}

// Whether a packet holds the generation that the COMMIT replaces.
class RestartInReset : public testing::TestWithParam<bool> {
  public:
    // Returns whether the CPU went through without the stop.
    static bool run(std::size_t accesses) {
        ScriptedDevice device;
        EXPECT_TRUE(device.start());
        device.settle();
        if (GetParam()) {
            device.hold();
        }
        const Bank expected = reset_values(device.settings());
        device.request_reset();
        device.stop_after(accesses);
        const bool is_undisturbed = finish(device);
        if (!is_undisturbed) {
            // RESET_DONE never comes before the settings.
            EXPECT_TRUE(device.resets() == 0 || device.settings() == expected);
            EXPECT_TRUE(device.start(0x3C));
            EXPECT_TRUE(finish(device));
        }
        EXPECT_EQ(device.settings(), expected);
        EXPECT_EQ(device.resets(), 1);
        EXPECT_EQ(device.reg(REG_HOST_STATE), 0U);
        EXPECT_EQ(device.reg(REG_ERR_STICKY), 0U);
        EXPECT_FALSE(device.is_transaction_open());
        return is_undisturbed;
    }
};

// HRS-02.
TEST_P(RestartInReset, AfterEachAccess) {
    std::size_t accesses = 1;
    while (!run(accesses)) {
        ASSERT_FALSE(HasFailure()) << "stopped after access " << accesses;
        accesses++;
    }
    EXPECT_GT(accesses, 46U);  // The whole HOST pass at least.
}

INSTANTIATE_TEST_SUITE_P(Reset, RestartInReset, testing::Bool());

}  // namespace
