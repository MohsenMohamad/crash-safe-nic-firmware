// DEV-02, DEV-04 to DEV-06, QUE-01 and the injections, with the complete record.

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

#include "interface/registers.h"
#include "interface/testbench.hpp"
#include "model/tests/recording.hpp"

namespace nic {
namespace {

constexpr std::uint64_t kStart = 1'000;
constexpr std::uint32_t kLastQueue = 4;  // Of the small profile.

std::vector<std::uint8_t> bytes(std::size_t count) { return std::vector<std::uint8_t>(count); }

/// A small device at 1 µs, with no event pending.
class Events : public testing::Test {
  public:
    Events() {
        device_->write(at(REG_EV_PENDING), 0xFFFFFFFF);
        device_->write(at(REG_QUEUE_PENDING), 0xFFFFFFFF);
        EXPECT_EQ(device_->read(at(REG_EV_PENDING)), 0);
        device_->run_until(kStart);
        static_cast<void>(recording_.take());
    }

    /// Without a trace in the record of the test.
    [[nodiscard]] std::uint32_t peek(std::uint32_t offset) {
        const Entries before = recording_.take();
        EXPECT_EQ(before, Entries{}) << "take the record first";
        const std::uint32_t value = device_->read(at(offset));
        static_cast<void>(recording_.take());
        return value;
    }

    Recording recording_;
    std::unique_ptr<Device> device_ = make_device(Profile::small, {}, recording_);
};

TEST_F(Events, LinkState) {
    device_->set_link(false, 7);  // The rate is ignored.
    EXPECT_EQ(recording_.take(),
              (Entries{level(kStart, at(REG_LINK_STATE), 0), event(kStart, EVENT_LINK)}));
    device_->set_link(true, 1'000'000);
    EXPECT_EQ(recording_.take(),
              (Entries{level(kStart, at(REG_LINK_STATE), 1), event(kStart, EVENT_LINK)}));
}

TEST_F(Events, LinkRate) {
    device_->set_link(true, 2'000'000);
    EXPECT_EQ(recording_.take(),
              (Entries{level(kStart, at(REG_LINK_RATE), 2'000'000), event(kStart, EVENT_LINK)}));
}

TEST_F(Events, LinkStateAndRateAreOneChange) {
    device_->set_link(false, 0);
    static_cast<void>(recording_.take());
    device_->set_link(true, 3'000'000);
    EXPECT_EQ(recording_.take(),
              (Entries{level(kStart, at(REG_LINK_STATE), 1),
                       level(kStart, at(REG_LINK_RATE), 3'000'000), event(kStart, EVENT_LINK)}));
}

TEST_F(Events, HostEnable) {
    for (std::uint32_t queue = 0; queue <= kLastQueue; ++queue) {
        for (const bool on : {true, false}) {
            device_->set_host_enable(queue, on);
            EXPECT_EQ(recording_.take(), (Entries{level(kStart, queue_at(queue, REG_Q_HOST), on),
                                                  queue_event(kStart, queue)}));
        }
    }
    EXPECT_EQ(peek(REG_QUEUE_PENDING), 0x1F);
    EXPECT_EQ(peek(REG_EV_PENDING), bit(EVENT_QUEUE));
}

TEST_F(Events, DriverOkAndReset) {
    device_->set_driver_ok(0x500000006);
    EXPECT_EQ(recording_.take(),
              (Entries{level(kStart, at(REG_FEAT_DRIVER_LOW), 6),
                       level(kStart, at(REG_FEAT_DRIVER_HIGH), 5),
                       level(kStart, at(REG_HOST_STATE), 2), event(kStart, EVENT_HOST)}));
    device_->request_reset();  // DEV-02: one change of the level, without a value 3 in between.
    EXPECT_EQ(recording_.take(),
              (Entries{level(kStart, at(REG_HOST_STATE), 1), event(kStart, EVENT_HOST)}));
    device_->set_driver_ok(0);
    EXPECT_EQ(recording_.take(), Entries{fault(kStart)});
    EXPECT_EQ(peek(REG_HOST_STATE), 1);
    EXPECT_EQ(peek(REG_FEAT_DRIVER_LOW), 6);
}

// FEAT_DRIVER changes only when DRIVER_OK rises, so a second call is impossible, also with
// the same features.
TEST_F(Events, DriverOkRisesOnce) {
    device_->set_driver_ok(0x500000006);
    device_->write(at(REG_EV_PENDING), 0xFF);
    static_cast<void>(recording_.take());
    for (const std::uint64_t features : {0x500000006UL, 0x500000007UL, 0x600000006UL, 0UL}) {
        device_->set_driver_ok(features);
        EXPECT_EQ(recording_.take(), Entries{fault(device_->now_ns())}) << features;
        EXPECT_EQ(peek(REG_FEAT_DRIVER_LOW), 6);
        EXPECT_EQ(peek(REG_FEAT_DRIVER_HIGH), 5);
        EXPECT_EQ(peek(REG_HOST_STATE), 2);
        EXPECT_EQ(peek(REG_EV_PENDING), 0);
    }
}

TEST_F(Events, Command) {
    device_->post_command(bytes(28));
    EXPECT_EQ(recording_.take(),
              (Entries{level(kStart, at(REG_CC_SEQ), 1),
                       level(kStart, at(REG_CC_STATE), 0x001C0001), event(kStart, EVENT_CTRL)}));
    device_->post_command(bytes(28));
    EXPECT_EQ(recording_.take(), Entries{fault(kStart)});
    EXPECT_EQ(peek(REG_CC_SEQ), 1);
}

TEST_F(Events, CommandSizes) {
    struct Case {
        std::size_t size;
        std::uint32_t cc_state;
    };
    for (const Case& c : std::to_array<Case>({
             {.size = 2, .cc_state = 0x00020001},
             {.size = 4096, .cc_state = 0x10000001},
             {.size = 4097, .cc_state = 0x10000003},
             {.size = 70000, .cc_state = 0x10000003},
         })) {
        Recording recording;
        const auto device = make_device(Profile::small, {}, recording);
        device->post_command(bytes(c.size));
        EXPECT_EQ(device->read(at(REG_CC_STATE)), c.cc_state);
        EXPECT_FALSE(has_fault(recording.take()));
    }
    for (const std::size_t size : {std::size_t{0}, std::size_t{1}}) {
        device_->post_command(bytes(size));
        EXPECT_TRUE(has_fault(recording_.take()));
    }
}

TEST_F(Events, Request) {
    for (const std::size_t size : {std::size_t{0}, std::size_t{19}, std::size_t{257}}) {
        device_->post_request(bytes(size));
    }
    EXPECT_EQ(recording_.take(), (Entries{fault(1'000), fault(1'000), fault(1'000)}));
    device_->post_request(bytes(256));
    EXPECT_EQ(recording_.take(),
              (Entries{level(1'000, at(REG_MB_STATE), 0x01000001), event(1'000, EVENT_MBOX)}));
    device_->post_request(bytes(20));
    EXPECT_EQ(recording_.take(), Entries{fault(1'000)});
}

TEST_F(Events, OldGeneration) {
    device_->hold_old_generation(true);
    EXPECT_EQ(recording_.take(),
              (Entries{level(kStart, at(REG_TBL_OLDEST), 0xFFFFFFFF), event(kStart, EVENT_TABLE)}));
    device_->hold_old_generation(false);
    EXPECT_EQ(recording_.take(),
              (Entries{level(kStart, at(REG_TBL_OLDEST), 0), event(kStart, EVENT_TABLE)}));
}

// The level is the value of ERR_STICKY: a second bit is a change, and so is each clear.
TEST_F(Events, Misuse) {
    device_->set_misuse(0x01);
    EXPECT_EQ(recording_.take(),
              (Entries{level(kStart, at(REG_ERR_STICKY), 0x01), event(kStart, EVENT_FATAL)}));
    device_->set_misuse(0x12);
    EXPECT_EQ(recording_.take(),
              (Entries{level(kStart, at(REG_ERR_STICKY), 0x13), event(kStart, EVENT_FATAL)}));
    device_->set_misuse(0x11);  // Set already.
    EXPECT_EQ(recording_.take(), Entries{});
    device_->write(at(REG_ERR_STICKY), 0xFFFFFFEC);  // Bits that are clear.
    EXPECT_EQ(recording_.take(), Entries{write(kStart, at(REG_ERR_STICKY), 0xFFFFFFEC)});
    device_->write(at(REG_ERR_STICKY), 0x01);
    EXPECT_EQ(recording_.take(), (Entries{write(kStart + 100, at(REG_ERR_STICKY), 0x01),
                                          event(kStart + 100, EVENT_FATAL)}));
    EXPECT_EQ(peek(REG_ERR_STICKY), 0x12);
    device_->write(at(REG_ERR_STICKY), 0x1F);
    EXPECT_EQ(recording_.take(), (Entries{write(kStart + 300, at(REG_ERR_STICKY), 0x1F),
                                          event(kStart + 300, EVENT_FATAL)}));
    device_->write(at(REG_ERR_STICKY), 0x1F);
    EXPECT_EQ(recording_.take(), Entries{write(kStart + 400, at(REG_ERR_STICKY), 0x1F)});
    device_->set_misuse(0x20);
    EXPECT_EQ(recording_.take(), Entries{fault(kStart + 500)});
    EXPECT_EQ(peek(REG_ERR_STICKY), 0);
}

// Decision 33: an error between the read and the clear is served by another pass.
TEST_F(Events, SecondMisuseSetsAClearedBitAgain) {
    device_->set_misuse(0x02);
    device_->write(at(REG_EV_PENDING), bit(EVENT_FATAL));
    static_cast<void>(recording_.take());
    device_->set_misuse(0x08);
    static_cast<void>(recording_.take());
    EXPECT_EQ(peek(REG_EV_PENDING), bit(EVENT_FATAL));
}

TEST_F(Events, NoChangeNoEvent) {
    device_->set_link(true, 1'000'000);
    device_->set_host_enable(0, false);
    device_->hold_old_generation(false);
    device_->set_misuse(0);
    EXPECT_EQ(recording_.take(), Entries{});

    device_->set_link(false, 0);
    device_->set_host_enable(0, true);
    device_->hold_old_generation(true);
    device_->set_misuse(3);
    device_->set_driver_ok(1);
    device_->request_reset();
    static_cast<void>(recording_.take());
    device_->set_link(false, 5);
    device_->set_host_enable(0, true);
    device_->hold_old_generation(true);
    device_->set_misuse(2);
    device_->request_reset();
    EXPECT_EQ(recording_.take(), Entries{});
    EXPECT_EQ(peek(REG_LINK_RATE), 1'000'000);
}

TEST_F(Events, ClearingIsPerBitAndQueueIsReadOnly) {
    for (std::uint32_t number = 0; number < EVENT_COUNT; ++number) {
        if (number != EVENT_QUEUE) {
            device_->raise_event(number);
        }
    }
    device_->raise_queue(1);
    device_->raise_queue(3);
    static_cast<void>(recording_.take());
    device_->write(at(REG_EV_PENDING), bit(EVENT_HOST) | bit(EVENT_QUEUE) | 0xFFFFFF00);
    device_->write(at(REG_QUEUE_PENDING), bit(1) | 0xFFFFFFE0);
    static_cast<void>(recording_.take());
    EXPECT_EQ(peek(REG_EV_PENDING), 0xFF & ~bit(EVENT_HOST));
    EXPECT_EQ(peek(REG_QUEUE_PENDING), bit(3));
    device_->write(at(REG_QUEUE_PENDING), bit(3));
    static_cast<void>(recording_.take());
    EXPECT_EQ(peek(REG_EV_PENDING), 0xFF & ~bit(EVENT_HOST) & ~bit(EVENT_QUEUE));
}

// DEV-04 and DEV-05: the clear covers what was set before it and nothing later.
TEST_F(Events, ChangeRightAfterTheClearSetsTheBitAgain) {
    device_->set_link(false, 0);
    device_->write(at(REG_EV_PENDING), bit(EVENT_LINK));
    device_->set_link(true, 1'000'000);
    static_cast<void>(recording_.take());
    EXPECT_EQ(peek(REG_EV_PENDING), bit(EVENT_LINK));
}

/// One way to change the level of each event, twice.
struct Cause {
    std::uint32_t event;
    std::function<void(Device&)> first;
    std::function<void(Device&)> second;
};

std::vector<Cause> causes() {
    return {
        {.event = EVENT_FATAL,
         .first = [](Device& d) { d.set_misuse(1); },
         .second = [](Device& d) { d.write(at(REG_ERR_STICKY), 1); }},
        {.event = EVENT_HOST,
         .first = [](Device& d) { d.set_driver_ok(0); },
         .second = [](Device& d) { d.request_reset(); }},
        {.event = EVENT_QUEUE,
         .first = [](Device& d) { d.set_host_enable(0, true); },
         .second = [](Device& d) { d.set_host_enable(kLastQueue, true); }},
        {.event = EVENT_CTRL,
         .first = [](Device& d) { d.post_command(bytes(2)); },
         .second = [](Device& d) { d.write(at(REG_CC_DONE), 1); }},
        {.event = EVENT_TABLE,
         .first = [](Device& d) { d.hold_old_generation(true); },
         .second = [](Device& d) { d.hold_old_generation(false); }},
        {.event = EVENT_TIMER,
         .first = [](Device& d) { d.write(at(REG_TIMER_ON), 1); },
         .second = [](Device& d) { d.write(at(REG_TIMER_ON), 1); }},
        {.event = EVENT_LINK,
         .first = [](Device& d) { d.set_link(false, 0); },
         .second = [](Device& d) { d.set_link(true, 1'000'000); }},
    };
}

std::vector<Entry> pending_and_lost(const Entries& entries) {
    std::vector<Entry> found;
    for (const Entry& entry : entries) {
        if (entry.kind == Observed::pending || entry.kind == Observed::lost) {
            found.push_back(entry);
        }
    }
    return found;
}

TEST_F(Events, LossTakesOneChangeWhenItHappens) {
    for (const Cause& cause : causes()) {
        const auto expected = [&](std::uint64_t time_ns, std::uint32_t queue, Observed kind) {
            return cause.event == EVENT_QUEUE ? queue_event(time_ns, queue, kind)
                                              : event(time_ns, cause.event, kind);
        };
        // A second request names the same next change. Neither a raised bit nor a
        // CPU start is a change.
        device_->lose_next(cause.event);
        device_->lose_next(cause.event);
        EXPECT_EQ(recording_.take(), Entries{}) << cause.event;
        if (cause.event == EVENT_QUEUE) {
            device_->raise_queue(1);
        } else {
            device_->raise_event(cause.event);
        }
        device_->restart_cpu(2);
        device_->write(at(REG_EV_PENDING), 0xFF);
        device_->write(at(REG_QUEUE_PENDING), 0x1F);
        static_cast<void>(recording_.take());

        const std::uint64_t first_ns = device_->now_ns();
        cause.first(*device_);
        EXPECT_EQ(pending_and_lost(recording_.take()),
                  Entries{expected(first_ns, 0, Observed::lost)});
        EXPECT_EQ(peek(REG_EV_PENDING), 0);

        const std::uint64_t second_ns = device_->now_ns();
        cause.second(*device_);
        EXPECT_EQ(pending_and_lost(recording_.take()),
                  Entries{expected(second_ns, kLastQueue, Observed::pending)});
        EXPECT_EQ(peek(REG_EV_PENDING), bit(cause.event));
        device_->write(at(REG_EV_PENDING), 0xFF);
        device_->write(at(REG_QUEUE_PENDING), 0x1F);
        static_cast<void>(recording_.take());
    }
}

// The mailbox slot cannot be emptied before stage 6, so it has one change only.
TEST_F(Events, LossOfARequestEvent) {
    device_->lose_next(EVENT_MBOX);
    device_->post_request(bytes(20));
    EXPECT_EQ(pending_and_lost(recording_.take()),
              Entries{event(kStart, EVENT_MBOX, Observed::lost)});
    EXPECT_EQ(peek(REG_EV_PENDING), 0);
}

TEST_F(Events, LossLeavesASetBitAndOtherEventsAlone) {
    device_->raise_event(EVENT_LINK);
    device_->lose_next(EVENT_LINK);
    device_->hold_old_generation(true);
    device_->set_link(false, 0);
    EXPECT_EQ(pending_and_lost(recording_.take()),
              (Entries{event(kStart, EVENT_LINK), event(kStart, EVENT_TABLE),
                       event(kStart, EVENT_LINK, Observed::lost)}));
    EXPECT_EQ(peek(REG_EV_PENDING), bit(EVENT_LINK) | bit(EVENT_TABLE));
}

TEST_F(Events, RaisedBitsAreRecordedEachTime) {
    device_->raise_event(EVENT_CTRL);
    device_->raise_event(EVENT_CTRL);
    device_->raise_queue(2);
    device_->raise_queue(2);
    EXPECT_EQ(recording_.take(), (Entries{event(kStart, EVENT_CTRL), event(kStart, EVENT_CTRL),
                                          queue_event(kStart, 2), queue_event(kStart, 2)}));
    EXPECT_EQ(peek(REG_CC_STATE), 0);
}

TEST_F(Events, ImpossibleCallsAreFaultsWithoutEffect) {
    device_->set_host_enable(kLastQueue + 1, true);
    device_->set_host_enable(0xFFFFFFFF, true);
    device_->raise_queue(kLastQueue + 1);
    device_->raise_event(EVENT_QUEUE);  // Raised through one of its queues.
    device_->raise_event(EVENT_COUNT);
    device_->lose_next(EVENT_COUNT);
    device_->restart_cpu(0);  // A power-on is not a restart of the CPU.
    device_->restart_cpu(4);
    EXPECT_EQ(recording_.take(), Entries(8, fault(kStart)));
    EXPECT_EQ(peek(REG_EV_PENDING), 0);
    EXPECT_EQ(peek(REG_BOOT_COUNT), 1);
}

TEST_F(Events, EveryRestartIsRecordedAndTakesNoTime) {
    device_->restart_cpu(1);
    device_->restart_cpu(2);
    device_->restart_cpu(2);
    EXPECT_EQ(recording_.take(),
              (Entries{cpu_start(kStart, 1), cpu_start(kStart, 2), cpu_start(kStart, 2)}));
    EXPECT_EQ(peek(REG_BOOT_COUNT), 4);
    EXPECT_EQ(peek(REG_START_CAUSE), 2);
}

}  // namespace
}  // namespace nic
