// START, the refused queue commands and RESET_DONE.

#include <gtest/gtest.h>

#include <array>
#include <cstdint>

#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"
#include "model/tests/recording.hpp"
#include "model/tests/traffic.hpp"

namespace nic {
namespace {

constexpr std::uint32_t kDisabled = 0;
constexpr std::uint32_t kRun = 1;
constexpr std::uint32_t kError = 5;

constexpr std::uint32_t kStop = 2;

class QueueCommands : public EachTraffic {
  public:
    /// The race that explains the refusal of a command, or 99 if it was not refused.
    std::uint32_t refusal(std::uint32_t queue, std::uint32_t command) {
        t.device->write(at(REG_ERR_STICKY), 1);
        const std::uint32_t state = t.peek(queue, REG_Q_STATE);
        static_cast<void>(t.recording.take());
        const std::uint64_t time = t.now();
        const std::uint32_t address = queue_at(queue, REG_Q_CMD);
        t.device->write(address, command);
        const Entries entries = t.recording.take();
        if (entries.size() < 2 || entries.at(1).kind != Observed::refused) {
            EXPECT_EQ(t.device->peek(REG_ERR_STICKY) & 1U, 0);
            return 99;
        }
        const std::uint32_t race = entries.at(1).value;
        EXPECT_EQ(entries, (Entries{write(time, address, command),
                                    about(time, Observed::refused, address, race),
                                    event(time, EVENT_FATAL)}));
        EXPECT_EQ(t.peek(queue, REG_Q_STATE), state);
        return race;
    }
    /// What the firmware reads before it decides.
    void look_at(std::uint32_t queue) {
        static_cast<void>(t.device->read(at(REG_HOST_STATE)));
        static_cast<void>(t.device->read(queue_at(queue, REG_Q_STATE)));
        static_cast<void>(t.device->read(queue_at(queue, REG_Q_HOST)));
    }
};

INSTANTIATE_TEST_SUITE_P(Queues, QueueCommands, testing::Values(Profile::primary, Profile::small),
                         profile_name);

TEST_P(QueueCommands, StartOfAQueueThatSends) {
    for (const std::uint32_t queue : {1U, t.control()}) {
        const std::uint64_t time = t.start(queue);
        EXPECT_EQ(
            t.recording.take(),
            (Entries{write(time, queue_at(queue, REG_Q_CMD), kStartCommand),
                     queue_event(time, queue), about(time, Observed::available_index, queue, 0)}));
        EXPECT_EQ(t.peek(queue, REG_Q_STATE), kRun);
    }
}

TEST_P(QueueCommands, StartOfAReceivingQueueReadsNothing) {
    static_cast<void>(t.offer_writable(2, 100));
    const std::uint64_t time = t.start(2);
    t.device->ring_doorbell(2);
    EXPECT_EQ(t.recording.take(),
              (Entries{write(time, queue_at(2, REG_Q_CMD), kStartCommand), queue_event(time, 2)}));
    EXPECT_EQ(t.peek(2, REG_Q_STATE), kRun);
}

TEST_P(QueueCommands, StartNeedsTheHostAndTheDriver) {
    t.device->set_host_enable(1, false);
    EXPECT_EQ(refusal(1, kStartCommand), 0);
    t.device->set_host_enable(1, true);
    EXPECT_EQ(refusal(1, kStartCommand), 99);
    EXPECT_EQ(refusal(1, kStartCommand), 0);  // It runs already.
    t.device->request_reset();                // Takes DRIVER_OK away.
    EXPECT_EQ(refusal(3, kStartCommand), 0);
    EXPECT_EQ(t.peek(3, REG_Q_STATE), kDisabled);
}

TEST_P(QueueCommands, UnlistedCommandsAreRefused) {
    look_at(1);
    for (const std::uint32_t command : {0U, 7U, 0x101U, 0xFFFFFFFFU}) {
        EXPECT_EQ(refusal(1, command), 0) << command;
    }
}

TEST_P(QueueCommands, OtherCommandsNeedAQueueThatRuns) {
    look_at(1);
    for (std::uint32_t command = kStop; command <= 6; ++command) {
        EXPECT_EQ(refusal(1, command), 0) << command;
    }
}

/// STOP and ABORT are legal, and faults until a later part. All others are refused.
TEST_P(QueueCommands, CommandsOfAQueueThatRunsOrHasFailed) {
    t.start(1);
    t.offer(3, {{.address = 0, .length = 100}});
    t.start(3);
    EXPECT_EQ(t.peek(3, REG_Q_STATE), kError);
    for (const std::uint32_t queue : {1U, 3U}) {
        look_at(queue);
        EXPECT_EQ(refusal(queue, kStartCommand), 0);
        for (std::uint32_t command = kStop; command <= 6; ++command) {
            EXPECT_EQ(refusal(queue, command), command <= 3 ? 99 : 0) << queue << ' ' << command;
        }
    }
}

TEST_P(QueueCommands, ResetExplainsARefusedStart) {
    look_at(1);
    t.device->request_reset();
    EXPECT_EQ(refusal(1, kStartCommand), 11);
    static_cast<void>(t.device->read(at(REG_HOST_STATE)));
    EXPECT_EQ(refusal(1, kStartCommand), 0);  // Now the firmware knows.
}

TEST_P(QueueCommands, ChangeOfTheQueueExplainsARefusedStart) {
    look_at(1);
    t.device->set_host_enable(1, false);
    EXPECT_EQ(refusal(1, kStartCommand), 13);
    EXPECT_EQ(refusal(3, kStartCommand), 99);  // Another queue is not concerned.
    t.device->request_reset();
    EXPECT_EQ(refusal(1, kStartCommand), 11);  // The reset goes before any other change.
    static_cast<void>(t.device->read(queue_at(1, REG_Q_HOST)));
    EXPECT_EQ(refusal(1, kStartCommand), 0);
}

TEST_P(QueueCommands, StartNeedsNoReadBeforeIt) { EXPECT_EQ(refusal(1, kStartCommand), 99); }

/// RNG-01 and QUE-03: both indices wrap, and the used index has its own count.
TEST_P(QueueCommands, StartTakesTheIndicesOfTheHost) {
    Traffic wrapped{GetParam(), 65'535};
    wrapped.ram.store<std::uint16_t>(wrapped.rings.at(1).setup().used + 2, 13);
    wrapped.offer_frame(1, to_address(kFactoryMac));
    wrapped.offer_frame(1, to_address(kFactoryMac));
    EXPECT_EQ(wrapped.device->next_fetch(1), 65'535);
    wrapped.start(1);
    EXPECT_EQ(wrapped.device->next_fetch(1), 1);
    wrapped.run(10'000);
    EXPECT_EQ(wrapped.rings.at(1).used_index(), 15);
    EXPECT_EQ(wrapped.rings.at(1).used(5).head, 0);
    EXPECT_EQ(wrapped.rings.at(1).used(6).head, 1);
}

TEST_P(QueueCommands, ResetDoneNeedsARequestAndStoppedQueues) {
    constexpr std::uint32_t kResetMisuse = 4;
    t.device->write(at(REG_RESET_DONE), 1);
    EXPECT_EQ(t.device->peek(REG_ERR_STICKY), kResetMisuse);
    t.device->write(at(REG_ERR_STICKY), kResetMisuse);
    t.device->request_reset();
    for (const std::uint32_t ignored : {0U, 2U, 0x80000001U}) {
        t.device->write(at(REG_RESET_DONE), ignored);
    }
    EXPECT_EQ(t.device->peek(REG_ERR_STICKY), 0);
    EXPECT_EQ(t.device->peek(REG_HOST_STATE), 1);

    t.device->write(at(REG_EV_PENDING), 0xFFFFFFFF);
    static_cast<void>(t.recording.take());
    const std::uint64_t time = t.now();
    t.device->write(at(REG_RESET_DONE), 1);
    EXPECT_EQ(t.recording.take(),
              (Entries{write(time, at(REG_RESET_DONE), 1), event(time, EVENT_HOST)}));
    EXPECT_EQ(t.device->peek(REG_HOST_STATE), 0);

    t.device->set_driver_ok(0);
    t.start(t.control());
    t.device->request_reset();
    t.device->write(at(REG_RESET_DONE), 1);
    EXPECT_EQ(t.device->peek(REG_ERR_STICKY), kResetMisuse);
    EXPECT_EQ(t.device->peek(REG_HOST_STATE), 1);
}

/// QUE-06.
TEST_P(QueueCommands, NoQueueFetchesWhileAResetIsRequested) {
    t.write(3, REG_Q_BURST, 0);
    t.offer_frame(3, to_address(kFactoryMac));
    t.start(0);
    t.start(1);
    t.start(3);
    t.start(t.control());
    static_cast<void>(t.offer_writable(0, 100));
    t.device->request_reset();
    t.offer_frame(1, to_address(kFactoryMac));
    static_cast<void>(t.offer_command(std::array<std::uint8_t, 3>{}));
    static_cast<void>(t.recording.take());
    t.device->ring_doorbell(1);
    t.device->ring_doorbell(t.control());
    t.write(3, REG_Q_BURST, 3'036);
    t.write(3, REG_Q_RATE, 0xFFFFFFFF);  // The tokens for the waiting frame.
    static_cast<void>(t.device->receive(to_address(kFactoryMac), t.now(), 0));
    t.run(100'000);
    EXPECT_EQ(t.take({Observed::available_index, Observed::fetch, Observed::fault}), Entries{});
    EXPECT_EQ(t.counter(6), 1);  // QUEUE.
}

}  // namespace
}  // namespace nic
