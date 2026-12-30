// STOP, RESUME and RELEASE, and what a queue does while it is not in RUN.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"
#include "model/tests/frames.hpp"
#include "model/tests/recording.hpp"
#include "model/tests/traffic.hpp"

namespace nic {
namespace {

constexpr std::uint32_t kLargest = 1'518;

// Counters.
constexpr std::uint32_t kQueueDrop = 6;
constexpr std::uint32_t kFetched = 11;
constexpr std::uint32_t kSent = 12;
constexpr std::uint32_t kDiscarded = 15;

class QueueStop : public EachTraffic {
  public:
    static Frame frame() { return to_address(kFactoryMac, kLargest); }
    /// The entries of a queue that becomes HALTED by itself.
    static Entries halted(std::uint64_t time, std::uint32_t queue) {
        return {level(time, queue_at(queue, REG_Q_STATE), kHalted), queue_event(time, queue)};
    }
    static Entries joined(Entries first, const Entries& second) {
        first.insert(first.end(), second.begin(), second.end());
        return first;
    }
    /// Of a queue that is DISABLED or HALTED.
    [[nodiscard]] bool accepts_ring(std::uint32_t queue, const RingSetup& ring) {
        static_cast<void>(t.recording.take());
        t.device->set_ring(queue, ring);
        return !has_fault(t.recording.take());
    }
    std::uint32_t misuse() {
        const std::uint32_t bits = t.device->peek(REG_ERR_STICKY);
        t.device->write(at(REG_ERR_STICKY), bits);
        return bits;
    }
};

INSTANTIATE_TEST_SUITE_P(Queues, QueueStop, testing::Values(Profile::primary, Profile::small),
                         profile_name);

/// QUE-01: STOPPING or ABORTING, and HALTED at the same moment.
TEST_P(QueueStop, NothingInFlight) {
    for (const std::uint32_t code : {kStop, kAbort}) {
        for (const std::uint32_t queue : {0U, 1U, t.control()}) {
            t.start(queue);
            static_cast<void>(t.recording.take());
            const std::uint64_t time = t.command(queue, code);
            EXPECT_EQ(t.device->read(queue_at(queue, REG_Q_STATE)), kHalted);
            EXPECT_EQ(t.recording.take(),
                      joined(joined({write(time, queue_at(queue, REG_Q_CMD), code),
                                     queue_event(time, queue)},
                                    halted(time, queue)),
                             {read(time + 100, queue_at(queue, REG_Q_STATE), kHalted)}));
            t.command(queue, kRelease);
        }
    }
}

/// Two changes, so the loss of the first does not hide the second.
TEST_P(QueueStop, OneLostEventOfTwo) {
    t.start(1);
    t.device->lose_next(EVENT_QUEUE);
    t.device->write(at(REG_QUEUE_PENDING), 0xFFFFFFFF);
    static_cast<void>(t.recording.take());
    const std::uint64_t time = t.command(1, kStop);
    EXPECT_EQ(t.take({Observed::pending, Observed::lost}),
              (Entries{queue_event(time, 1, Observed::lost), queue_event(time, 1)}));
    EXPECT_EQ(t.device->peek(REG_QUEUE_PENDING), 2);
}

/// STOPPING finishes what was fetched and nothing else. COA-05: one notification.
TEST_P(QueueStop, ChainsInFlightAreReturned) {
    t.offer_frame(1, frame());
    t.offer_frame(1, frame());
    const std::uint64_t begin = t.start(1);
    t.run(200);
    static_cast<void>(t.recording.take());
    const std::uint64_t time = t.command(1, kStop);
    t.offer_frame(1, frame());
    t.device->ring_doorbell(1);
    const std::uint64_t first = begin + 2'000 + t.wire_ns(kLargest);
    const std::uint64_t second = first + t.wire_ns(kLargest);
    t.device->run_until(second);
    EXPECT_EQ(t.state(1), kStopping);
    EXPECT_EQ(t.peek(1, REG_Q_INFLIGHT), 1);
    EXPECT_EQ(t.device->next_fetch(1), 2);
    t.run_through(second);
    EXPECT_EQ(t.state(1), kHalted);
    t.run(100'000);
    EXPECT_EQ(
        t.take({Observed::available_index, Observed::fetch, Observed::used_index,
                Observed::available_flags, Observed::notify, Observed::level, Observed::pending}),
        joined({queue_event(time, 1), about(first, Observed::used_index, 1, 1, 0),
                about(second, Observed::used_index, 1, 2, 1),
                about(second, Observed::available_flags, 1, 0), about(second, Observed::notify, 1)},
               halted(second, 1)));
    EXPECT_EQ(t.device->next_fetch(1), 2);
    EXPECT_EQ(t.counter(kSent), 2);

    // R3: the third chain needs no doorbell. In RUN each chain is notified.
    t.offer_frame(1, frame());
    const std::uint64_t resumed = t.command(1, kResume);
    EXPECT_EQ(t.state(1), kRun);
    t.run(100'000);
    EXPECT_EQ(
        t.take({Observed::fetch, Observed::notify}),
        (Entries{about(resumed, Observed::fetch, 1, 2, 2), about(resumed, Observed::fetch, 1, 3, 3),
                 about(resumed + 2'000 + t.wire_ns(kLargest), Observed::notify, 1),
                 about(resumed + 2'000 + (2 * t.wire_ns(kLargest)), Observed::notify, 1)}));
    EXPECT_EQ(t.rings.at(1).used_index(), 4);
    EXPECT_EQ(misuse(), 0);
}

/// COA-05 with RNG-03, and only without a reset request.
TEST_P(QueueStop, WaitingNotificationIsWithheld) {
    struct Case {
        bool suppressed;  ///< Until the chain is used.
        bool suppressed_at_the_end;
        bool reset;
        std::size_t entries;  ///< The read of the flags, and the notification.
    };
    for (const auto& [suppressed, suppressed_at_the_end, reset, expected] :
         {Case{.suppressed = false, .suppressed_at_the_end = false, .reset = false, .entries = 2},
          Case{.suppressed = false, .suppressed_at_the_end = true, .reset = false, .entries = 1},
          Case{.suppressed = true, .suppressed_at_the_end = false, .reset = false, .entries = 2},
          Case{.suppressed = false, .suppressed_at_the_end = false, .reset = true, .entries = 0}}) {
        Traffic own{GetParam()};
        own.latencies.set(1, DmaStep::data, 50'000);
        own.offer_frame(1, frame());
        own.offer_frame(1, frame());
        own.rings.at(1).suppress_notifications(suppressed);
        own.start(1);
        own.command(1, kStop);
        own.run(40'000);
        EXPECT_EQ(own.rings.at(1).used_index(), 1);
        own.rings.at(1).suppress_notifications(suppressed_at_the_end);
        if (reset) {
            own.device->request_reset();
        }
        own.run(100'000);
        EXPECT_EQ(own.state(1), kHalted);
        EXPECT_EQ(own.rings.at(1).used_index(), 2);
        EXPECT_EQ(own.take({Observed::available_flags, Observed::notify}).size(), expected);
    }
}

/// The notification of a chain is not made up for in the next use of the queue.
TEST_P(QueueStop, NothingWaitsAfterAReset) {
    static_cast<void>(t.offer_writable(0, 100));
    static_cast<void>(t.offer_writable(0, 100));
    t.start(0);
    static_cast<void>(t.device->receive(to_address(kFactoryMac), t.now(), 0));
    t.run(1);
    t.command(0, kStop);
    t.device->request_reset();
    t.run(10'000);
    t.command(0, kRelease);
    t.device->write(at(REG_RESET_DONE), 1);
    EXPECT_EQ(misuse(), 0);
    t.device->set_driver_ok(0);
    t.start(0);
    static_cast<void>(t.device->receive(to_address(kFactoryMac), t.now(), 0));
    t.run(1);
    t.command(0, kAbort);
    t.run(10'000);
    EXPECT_EQ(t.state(0), kHalted);
    const Entries entries = t.take({Observed::discard, Observed::notify});
    ASSERT_EQ(entries.size(), 1);
    EXPECT_EQ(entries.front().kind, Observed::discard);
}

/// VHU-10: the present memory table does not have the ring any more.
TEST_P(QueueStop, FlagsAreReadInTheMemoryOfTheLastChain) {
    t.offer_frame(1, frame());
    t.start(1);
    t.command(1, kStop);
    GuestRam other{0x900000};
    t.device->set_memory(std::array{other.region()});
    t.run(100'000);
    const Entries entries = t.recording.take();
    EXPECT_FALSE(has_fault(entries));
    EXPECT_TRUE(std::ranges::contains(entries, Observed::notify, &Entry::kind));
}

/// R3: a chain without tokens counts as not fetched.
TEST_P(QueueStop, ChainThatWaitsForTokensIsForgotten) {
    t.write(1, REG_Q_BURST, kLargest);
    t.offer_frame(1, frame());
    const std::uint64_t place = t.offer_frame(1, Frame(kLargest, 0x11));
    t.start(1);
    t.run(100'000);
    EXPECT_EQ(t.peek(1, REG_Q_THROTTLED), 1);
    EXPECT_EQ(t.counter(kFetched), 1);
    t.command(1, kStop);
    EXPECT_EQ(t.state(1), kHalted);
    EXPECT_EQ(t.device->next_fetch(1), 1);
    EXPECT_EQ(t.peek(1, REG_Q_THROTTLED), 1);
    t.write(1, REG_Q_THROTTLED, 1);  // No frame is held, so the bit goes.
    EXPECT_EQ(t.peek(1, REG_Q_THROTTLED), 0);
    t.write(1, REG_Q_RATE, 1'000'000);
    t.run(100'000);
    EXPECT_EQ(t.counter(kFetched), 1);
    t.write(1, REG_Q_RATE, 0);

    // The device reads the descriptor again, which is shorter now.
    t.rings.at(1).describe(1, {.address = place - Traffic::HEADER, .length = 72});
    t.command(1, kResume);
    t.run(100'000);
    ASSERT_EQ(t.cable.frames.size(), 2);
    EXPECT_EQ(t.cable.frames.back().frame, Frame(60, 0x11));
}

/// DEV-08.
TEST_P(QueueStop, ResumeFillsTheBucket) {
    t.write(1, REG_Q_BURST, 100);
    for (int count = 0; count < 3; ++count) {
        t.offer_frame(1, to_address(kFactoryMac, 60));
    }
    t.start(1);
    for (std::uint32_t round = 1; round <= 2; ++round) {
        t.run(100'000);
        EXPECT_EQ(t.counter(kSent), round);
        EXPECT_EQ(t.peek(1, REG_Q_THROTTLED), 1);
        t.command(1, kStop);
        t.command(1, kResume);
    }
    t.run(100'000);
    EXPECT_EQ(t.counter(kSent), 3);
    EXPECT_EQ(t.peek(1, REG_Q_THROTTLED), 0);  // Cleared by RESUME, and nothing waits.
}

/// Chains that were fetched before the bad one are finished in ERROR and in STOPPING.
TEST_P(QueueStop, QueueInError) {
    t.offer_frame(1, frame());
    t.offer(1, {{.address = 0, .length = 100}});
    const std::uint64_t begin = t.start(1);
    EXPECT_EQ(t.state(1), kError);
    t.command(1, kStop);
    EXPECT_EQ(t.state(1), kStopping);
    t.run_through(begin + 2'000 + t.wire_ns(kLargest));
    EXPECT_EQ(t.state(1), kHalted);
    EXPECT_EQ(t.peek(1, REG_Q_ERR), 4);
    EXPECT_EQ(t.device->next_fetch(1), 1);
    t.command(1, kResume);  // QRC-02: it meets the bad chain again.
    EXPECT_EQ(t.state(1), kError);
    t.command(1, kStop);
    EXPECT_EQ(t.state(1), kHalted);
    t.rings.at(1).describe(1, {.address = GuestRam::BASE, .length = 72});
    t.command(1, kResume);
    EXPECT_EQ(t.state(1), kRun);
    EXPECT_EQ(t.peek(1, REG_Q_ERR), 0);
    t.run(100'000);
    EXPECT_EQ(t.counter(kSent), 2);
}

TEST_P(QueueStop, HaltedQueueReadsNothing) {
    t.start(0);
    t.start(1);
    t.command(0, kStop);
    t.command(1, kStop);
    static_cast<void>(t.offer_writable(0, 100));
    t.offer_frame(1, frame());
    static_cast<void>(t.recording.take());
    t.device->ring_doorbell(0);
    t.device->ring_doorbell(1);
    static_cast<void>(t.device->receive(to_address(kFactoryMac), t.now(), 0));
    t.run(100'000);
    EXPECT_EQ(t.counter(kQueueDrop), 1);
    EXPECT_EQ(t.take({Observed::available_index, Observed::fetch}), Entries{});
    // An RX queue reads nothing at RESUME either (QUE-03).
    t.command(0, kResume);
    EXPECT_EQ(t.take({Observed::available_index, Observed::fetch}), Entries{});
    static_cast<void>(t.device->receive(to_address(kFactoryMac), t.now(), 0));
    t.run(1);
    EXPECT_EQ(t.peek(0, REG_Q_INFLIGHT), 1);
}

/// The table of the queue commands: only what is legal changes something.
TEST_P(QueueStop, CommandsOfEachState) {
    struct Case {
        std::uint32_t state;
        std::vector<std::uint32_t> legal;
    };
    for (const auto& [state, legal] :
         {Case{.state = kDisabled, .legal = {kStartCommand}},
          Case{.state = kRun, .legal = {kStop, kAbort}},
          Case{.state = kStopping, .legal = {kAbort}}, Case{.state = kAborting, .legal = {kForce}},
          Case{.state = kHalted, .legal = {kResume, kRelease}},
          Case{.state = kError, .legal = {kStop, kAbort}}}) {
        for (std::uint32_t code = 0; code <= 7; ++code) {
            Traffic own{GetParam()};
            own.latencies.set(0, DmaStep::data, kStuck);
            if (state != kDisabled) {
                own.offer_frame(1, frame());
                own.start(1);
            }
            if (state == kError) {
                own.rings.at(1).offer(8);
                own.device->ring_doorbell(1);
            } else if (state == kStopping) {
                own.command(1, kStop);
            } else if (state == kAborting) {
                own.command(1, kAbort);
            } else if (state == kHalted) {
                own.device->finish_dma(0, DmaStep::data);
                own.run(100'000);
                own.command(1, kStop);
            }
            ASSERT_EQ(own.state(1), state);
            own.command(1, code);
            EXPECT_EQ(own.device->peek(REG_ERR_STICKY), std::ranges::contains(legal, code) ? 0 : 1)
                << state << ' ' << code;
        }
    }
}

TEST_P(QueueStop, ResumeNeedsTheHostAndTheDriver) {
    t.start(1);
    t.command(1, kStop);
    t.device->set_host_enable(1, false);
    t.command(1, kResume);
    EXPECT_EQ(misuse(), 1);
    t.device->set_host_enable(1, true);
    t.command(1, kResume);
    EXPECT_EQ(misuse(), 0);
    EXPECT_EQ(t.state(1), kRun);
    t.command(1, kStop);
    t.device->request_reset();
    t.command(1, kResume);
    EXPECT_EQ(misuse(), 1);
    EXPECT_EQ(t.state(1), kHalted);
}

/// The configured base stays, and the used index comes from the ring.
TEST_P(QueueStop, StartAfterRelease) {
    Traffic own{GetParam(), 65'535};
    own.offer_frame(1, frame());
    own.offer_frame(1, frame());
    own.start(1);
    own.run(100'000);
    own.command(1, kStop);
    EXPECT_EQ(own.device->next_fetch(1), 1);
    const std::uint32_t bytes = own.peek(1, REG_Q_BYTES);
    static_cast<void>(own.recording.take());
    const std::uint64_t time = own.command(1, kRelease);
    EXPECT_EQ(own.recording.take(),
              (Entries{write(time, queue_at(1, REG_Q_CMD), kRelease), queue_event(time, 1)}));
    EXPECT_EQ(own.state(1), kDisabled);
    EXPECT_EQ(own.device->next_fetch(1), 65'535);
    EXPECT_EQ(own.peek(1, REG_Q_BYTES), bytes);
    own.ram.store<std::uint16_t>(own.rings.at(1).setup().used + 2, 40);
    own.start(1);
    own.run(100'000);
    EXPECT_EQ(own.counter(kFetched), 4);
    EXPECT_EQ(own.rings.at(1).used_index(), 42);
}

/// RESUME uses a new ring, but neither its base nor its used index.
TEST_P(QueueStop, NewRingOfAHaltedQueue) {
    DriverRing moved{t.ram, t.place(DriverRing::BYTES), 4};
    t.offer_frame(1, frame());
    const std::uint64_t begin = t.start(1);
    t.device->set_host_enable(1, false);
    RingSetup setup = t.rings.at(1).setup();
    EXPECT_FALSE(accepts_ring(1, setup));  // RUN.
    t.command(1, kStop);
    EXPECT_FALSE(accepts_ring(1, setup));  // STOPPING.
    t.run_through(begin + 2'000 + t.wire_ns(kLargest));
    ASSERT_EQ(t.state(1), kHalted);
    setup = moved.setup();
    setup.base = 77;
    EXPECT_TRUE(accepts_ring(1, setup));
    EXPECT_EQ(t.device->next_fetch(1), 1);
    t.device->set_host_enable(1, true);
    EXPECT_FALSE(accepts_ring(1, setup));

    const std::uint64_t place = t.place(72);
    moved.describe(3, {.address = place, .length = 72});
    moved.offer(0);  // Index 0 has been used already.
    moved.offer(3);
    t.command(1, kResume);
    t.run(100'000);
    EXPECT_EQ(t.counter(kSent), 2);
    EXPECT_EQ(moved.used_index(), 2);
    EXPECT_EQ(moved.used(1).head, 3);
}

/// R11 and R13 for the commands that need more than START.
TEST_P(QueueStop, RacesOfARefusedCommand) {
    const auto refusal = [&](std::uint32_t code) {
        static_cast<void>(t.recording.take());
        t.command(1, code);
        const Entries entries = t.take({Observed::refused});
        return entries.size() == 1 ? entries.front().value : 99;
    };
    t.latencies.set(0, DmaStep::data, kStuck);
    t.offer_frame(1, frame());
    t.start(1);
    t.command(1, kAbort);
    static_cast<void>(t.device->read(at(REG_HOST_STATE)));
    static_cast<void>(t.device->read(queue_at(1, REG_Q_STATE)));
    static_cast<void>(t.device->read(queue_at(1, REG_Q_HOST)));
    t.device->finish_dma(0, DmaStep::data);
    EXPECT_EQ(refusal(kForce), 13);  // HALTED came first.
    EXPECT_EQ(refusal(kStop), 0);
    static_cast<void>(t.device->read(queue_at(1, REG_Q_STATE)));
    EXPECT_EQ(refusal(kForce), 0);
    t.device->request_reset();
    EXPECT_EQ(refusal(kResume), 11);
    EXPECT_EQ(refusal(kRelease), 99);
    EXPECT_EQ(t.counter(kDiscarded), 1);
}

/// SYS-05, RST-01 and the way back to traffic.
TEST_P(QueueStop, ResetOfQueuesThatRan) {
    for (std::uint32_t queue = 0; queue < t.queues(); ++queue) {
        t.start(queue);
    }
    t.offer_frame(1, frame());
    t.device->ring_doorbell(1);
    t.device->request_reset();
    t.run(100'000);
    EXPECT_EQ(t.rings.at(1).used_index(), 1);  // R1: the chain is returned as in RUN.
    for (std::uint32_t queue = 0; queue < t.queues(); ++queue) {
        t.command(queue, kAbort);
        t.device->write(at(REG_RESET_DONE), 1);
        EXPECT_EQ(misuse(), 4);
        t.command(queue, kRelease);
    }
    t.device->write(at(REG_RESET_DONE), 1);
    EXPECT_EQ(misuse(), 0);
    EXPECT_EQ(t.device->peek(REG_HOST_STATE), 0);
    t.device->set_driver_ok(0);
    t.start(1);
    t.run(100'000);
    EXPECT_EQ(t.counter(kSent), 2);  // From the base again.
}

}  // namespace
}  // namespace nic
