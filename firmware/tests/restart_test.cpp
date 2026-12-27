// The CPU stops after each single access of the start sequence, of a pass for every
// event and of the execution of a control command. The next start gets nothing but the
// device and the retained RAM.

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <ostream>
#include <string>
#include <utility>
#include <vector>

#include "firmware/tests/commands.hpp"
#include "firmware/tests/scripted_device.hpp"
#include "interface/registers.h"

namespace {

constexpr std::uint32_t before = 40'000;
constexpr std::uint32_t after = 47'000;

// What an undisturbed firmware leaves behind, whatever the CPU did before.
void expect_recovered(ScriptedDevice& device) {
    ASSERT_TRUE(device.start(0x3C));
    const std::uint32_t count = device.retained(0x0FFC);
    EXPECT_EQ(device.retained(0x0FF8), 0x54524143U);
    EXPECT_EQ(device.retained(0x1000 + ((count - 1) * 8)), after);
    EXPECT_EQ(device.retained(0x1004 + ((count - 1) * 8)), 0x0000FF01U);
    EXPECT_EQ(device.reg(REG_FEAT_OFFER_LOW), 0x00CF0020U);
    EXPECT_EQ(device.reg(REG_FEAT_OFFER_HIGH), 0x10200001U);
    EXPECT_EQ(device.reg(REG_FW_STATE), 1U);
    EXPECT_EQ(device.reg(REG_TIMER_ON), 1U);
    EXPECT_EQ(device.reg(REG_TIMER_CMP), after + 10'000);

    device.settle();
    EXPECT_EQ(device.reg(REG_EV_PENDING), 0U);
    EXPECT_EQ(device.reg(REG_QUEUE_PENDING), 0U);
    EXPECT_EQ(device.reg(REG_ERR_STICKY), 0U);
    EXPECT_EQ(device.reg(REG_HOST_STATUS), device.reg(REG_LINK_STATE));
    EXPECT_EQ(device.reg(REG_CC_STATE), 0U);
    EXPECT_TRUE(device.faults().empty());
    // Each record in the trace is complete. Two starts, at most 9 services, and two
    // records of the command, which can run twice.
    ASSERT_LE(device.retained(0x0FFC), 15U);
    for (std::uint32_t number = 0; number < device.retained(0x0FFC); number++) {
        const std::uint32_t code = device.retained(0x1004 + (number * 8)) & 0xFFFFU;
        EXPECT_TRUE(code == 0xFF01U || code == 0xFF02U || code == 0xFF04U || code == 0xFF05U)
            << "record " << number;
    }
    // Every level was served: the next sweep finds nothing.
    device.set_time(after + 10'000);
    device.raise(EVENT_TIMER);
    EXPECT_EQ(device.settle(), 1);
}

TEST(Restart, AfterEachAccessOfTheStartSequence) {
    std::size_t stops = 0;
    for (std::size_t accesses = 1;; accesses++) {
        SCOPED_TRACE(accesses);
        ScriptedDevice device;
        device.set_time(before);
        device.stop_after(accesses);
        if (device.start()) {
            break;
        }
        stops++;
        // The count is right as soon as the magic is there.
        if (device.retained(0x0FF8) == 0x54524143U) {
            ASSERT_LE(device.retained(0x0FFC), 1U);
        }
        device.set_time(after);
        expect_recovered(device);
    }
    // 7 accesses up to a new trace header, then 9.
    EXPECT_EQ(stops, 16U);
}

struct Handler {
    std::uint32_t event;
    std::size_t accesses;  // By the tables in docs/spec/firmware.md and docs/plan.md.
};

void PrintTo(const Handler& handler, std::ostream* out) { *out << "event " << handler.event; }

class RestartInHandler : public testing::TestWithParam<Handler> {};

TEST_P(RestartInHandler, AfterEachAccess) {
    std::size_t stops = 0;
    for (std::size_t accesses = 1;; accesses++) {
        SCOPED_TRACE(accesses);
        ScriptedDevice device;
        device.set_time(before - 10'000);
        ASSERT_TRUE(device.start());
        device.settle();
        device.set_time(before);
        device.reg(REG_ERR_STICKY) = GetParam().event == EVENT_FATAL ? 1 : 0;
        device.reg(REG_HOST_STATE) = 2;
        device.reg(REG_LINK_STATE) = 0;
        device.post(Command{7, 7});
        device.reg(REG_EV_PENDING) = 0;
        device.reg(REG_MB_STATE) = 0x00140001;
        for (std::uint32_t queue = 0; queue < 9; queue++) {
            device.queue_reg(queue, REG_Q_HOST) = 1;
            device.reg(REG_QUEUE_PENDING) |= GetParam().event == EVENT_QUEUE ? 1U << queue : 0;
        }
        device.raise(GetParam().event);
        device.stop_after(accesses);
        if (device.pass()) {
            break;
        }
        stops++;
        device.set_time(after);
        expect_recovered(device);
    }
    EXPECT_EQ(stops, GetParam().accesses);
}

INSTANTIATE_TEST_SUITE_P(Restart, RestartInHandler,
                         testing::Values(Handler{.event = EVENT_FATAL, .accesses = 9},
                                         Handler{.event = EVENT_HOST, .accesses = 28},
                                         Handler{.event = EVENT_QUEUE, .accesses = 26},
                                         Handler{.event = EVENT_CTRL, .accesses = 16},
                                         Handler{.event = EVENT_TABLE, .accesses = 6},
                                         Handler{.event = EVENT_TIMER, .accesses = 35},
                                         Handler{.event = EVENT_MBOX, .accesses = 5},
                                         Handler{.event = EVENT_LINK, .accesses = 10}));

// Which packets hold an old generation while a command is executed.
enum class Packets : std::uint8_t {
    none,           // The command completes in one pass.
    before_begin,   // It waits in step 4.
    before_commit,  // It waits in step 5.
};

struct Interrupted {
    std::string name;
    std::uint32_t capabilities;
    Command command;
    bool truncated;
    std::uint32_t status;
    Packets packets;
};

void PrintTo(const Interrupted& execution, std::ostream* out) { *out << execution.name; }

class RestartInExecution : public testing::TestWithParam<Interrupted> {
  public:
    // An idle firmware, then the command in the slot.
    static ScriptedDevice begin() {
        ScriptedDevice device(GetParam().capabilities);
        device.reg(REG_FEAT_DRIVER_LOW) = static_cast<std::uint32_t>(offered);
        device.reg(REG_FEAT_DRIVER_HIGH) = static_cast<std::uint32_t>(offered >> 32U);
        EXPECT_TRUE(device.start());
        device.settle();
        if (GetParam().packets == Packets::before_begin) {
            device.reg(REG_TBL_OLDEST) = device.reg(REG_TBL_GEN) - 1;
        } else if (GetParam().packets == Packets::before_commit) {
            device.hold();
        }
        device.post(GetParam().command, GetParam().truncated);
        return device;
    }

    // Runs until nothing is left to do. The old packets end when the firmware is idle.
    // Returns false if the CPU stopped.
    static bool finish(ScriptedDevice& device) {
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

    // The next start decides from the slot alone: one answer, and the same settings.
    static void expect_completed(ScriptedDevice& device, const Bank& settings) {
        EXPECT_EQ(device.settings(), settings);
        EXPECT_EQ(device.statuses(), std::vector<std::uint32_t>{GetParam().status});
        EXPECT_EQ(device.reg(REG_CC_STATE), 0U);
        EXPECT_EQ(device.reg(REG_ERR_STICKY), 0U);
        EXPECT_FALSE(device.is_transaction_open());
        EXPECT_TRUE(device.faults().empty());
    }
};

TEST_P(RestartInExecution, AfterEachAccess) {
    ScriptedDevice undisturbed = begin();
    const Bank old_settings = undisturbed.settings();
    ASSERT_TRUE(finish(undisturbed));
    const Bank settings = undisturbed.settings();
    EXPECT_EQ(settings != old_settings, GetParam().status == 0);
    expect_completed(undisturbed, settings);

    for (std::size_t accesses = 1;; accesses++) {
        SCOPED_TRACE(accesses);
        ScriptedDevice device = begin();
        device.stop_after(accesses);
        if (finish(device)) {
            break;
        }
        // The settings of either side, never a mixture. An answer comes after them.
        const bool is_committed = device.settings() == settings;
        EXPECT_TRUE(is_committed || device.settings() == old_settings);
        EXPECT_TRUE(is_committed || device.statuses().empty());
        ASSERT_TRUE(device.start(0x3C));
        ASSERT_TRUE(finish(device));
        expect_completed(device, settings);
    }
}

// The second start is cut off too, at any access.
TEST(RestartTwice, InTheExecutionOfVlanAdd) {
    const auto begin = [] {
        ScriptedDevice device;
        device.reg(REG_FEAT_DRIVER_LOW) = static_cast<std::uint32_t>(offered);
        EXPECT_TRUE(device.start());
        device.settle();
        device.post(vlan_add(7));
        return device;
    };
    // One VLAN_ADD makes 24 accesses.
    for (std::size_t first = 1; first <= 24; first++) {
        for (std::size_t second = 1; second <= 100; second++) {
            SCOPED_TRACE(testing::Message() << first << " and " << second);
            ScriptedDevice device = begin();
            device.stop_after(first);
            ASSERT_EQ(device.pass(), std::nullopt);
            device.stop_after(second);
            bool goes_on = device.start(0x3C);
            while (goes_on) {
                goes_on = device.pass().has_value();
            }
            ASSERT_TRUE(device.start(0xC3));
            device.settle();
            ASSERT_EQ(device.statuses(), std::vector<std::uint32_t>{0});
            ASSERT_EQ(device.settings().at(0x200), 0xC0DE0200U | 0x80U);
        }
    }
}

std::vector<Interrupted> interrupted() {
    Command truncated = mac_table(1, 1);
    truncated.resize(4096, 0);
    std::vector<Interrupted> executions;
    const auto add = [&](const std::string& name, const Command& command, std::uint32_t status) {
        for (const auto& [profile, capabilities] :
             {std::pair{"Primary", ScriptedDevice::primary}, {"Small", ScriptedDevice::small}}) {
            for (const auto& [wait, packets] : {std::pair{"", Packets::none},
                                                {"WaitsForBegin", Packets::before_begin},
                                                {"WaitsAfterCommit", Packets::before_commit}}) {
                executions.push_back({.name = profile + name + wait,
                                      .capabilities = capabilities,
                                      .command = command,
                                      .truncated = name == "Truncated",
                                      .status = status,
                                      .packets = packets});
            }
        }
    };
    add("VlanAdd", vlan_add(7), 0);
    add("VlanAddTooHigh", vlan_add(4096), 1);
    add("RssConfig", rss_config(rss_table(128, 2)), 0);
    add("MacTableSet", mac_table(2, 2), 0);
    add("LongMacTableSet", mac_table(60, 2), 0);
    add("LongMacTableSetWithoutTheSecondList", mac_table(60, 0), 0);
    add("Truncated", truncated, 0);
    return executions;
}

INSTANTIATE_TEST_SUITE_P(Restart, RestartInExecution, testing::ValuesIn(interrupted()),
                         [](const testing::TestParamInfo<Interrupted>& execution) {
                             return execution.param.name;
                         });

}  // namespace
