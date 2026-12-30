// ABORT and FORCE: chains that are given up, and operations that go on without them. Times
// are worked out by hand.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>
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
constexpr std::uint8_t kUntouched = 0xEE;

// Counters.
constexpr std::uint32_t kDelivered = 1;
constexpr std::uint32_t kBufferSize = 8;
constexpr std::uint32_t kReceiveDiscard = 9;
constexpr std::uint32_t kFetched = 11;
constexpr std::uint32_t kSent = 12;
constexpr std::uint32_t kTooLong = 13;
constexpr std::uint32_t kNoLink = 14;
constexpr std::uint32_t kTransmitDiscard = 15;

Entry late_end(std::uint64_t time_ns, std::uint32_t queue, std::uint64_t chain, DmaStep step) {
    return about(time_ns, Observed::dma_end, queue, std::to_underlying(step) | NO_EFFECT, chain);
}
Entry discard(std::uint64_t time_ns, std::uint32_t queue, std::uint64_t chain) {
    return about(time_ns, Observed::discard, queue, 0, chain);
}

class QueueAbort : public EachTraffic {
  public:
    static Frame frame() { return to_address(kFactoryMac, kLargest); }
    void receive(const Frame& bytes = to_address(kFactoryMac)) {
        static_cast<void>(t.device->receive(bytes, t.now(), 0));
        t.run(1);
    }
    std::uint32_t misuse() {
        const std::uint32_t bits = t.device->peek(REG_ERR_STICKY);
        t.device->write(at(REG_ERR_STICKY), bits);
        return bits;
    }
    void expect_state(std::uint32_t queue, std::uint32_t state, std::uint32_t in_flight) {
        EXPECT_EQ(t.state(queue), state);
        EXPECT_EQ(t.peek(queue, REG_Q_INFLIGHT), in_flight);
    }
    /// What a chain does, and what follows for the queue.
    [[nodiscard]] Entries take_chains() {
        return t.take({Observed::fetch, Observed::dma_begin, Observed::dma_end,
                       Observed::guest_write, Observed::used_element, Observed::used_index,
                       Observed::notify, Observed::frame_sent, Observed::discard, Observed::level,
                       Observed::frame_end, Observed::fault});
    }
    static Entry halted(std::uint64_t time_ns, std::uint32_t queue) {
        return level(time_ns, queue_at(queue, REG_Q_STATE), kHalted);
    }
};

INSTANTIATE_TEST_SUITE_P(Queues, QueueAbort, testing::Values(Profile::primary, Profile::small),
                         profile_name);

/// QUE-07 and QUE-09 at each step of a frame. Read until 1,000, on the wire until 2,215,
/// returned at 3,215.
TEST_P(QueueAbort, EachStepOfAFrame) {
    const std::uint64_t wire = t.wire_ns(kLargest);
    struct Case {
        std::uint64_t abort;
        std::uint64_t halted;
        std::uint32_t sent;  ///< Frames that have left before RESUME.
        std::uint32_t returned;
    };
    for (const auto& [abort, halted_at, sent, returned] :
         {Case{.abort = 999, .halted = 1'000, .sent = 0, .returned = 0},
          Case{.abort = 1'000, .halted = 1'000 + wire, .sent = 1, .returned = 0},
          Case{.abort = 999 + wire, .halted = 1'000 + wire, .sent = 1, .returned = 0},
          Case{.abort = 1'000 + wire, .halted = 2'000 + wire, .sent = 1, .returned = 0},
          Case{.abort = 1'999 + wire, .halted = 2'000 + wire, .sent = 1, .returned = 0},
          Case{.abort = 2'000 + wire, .halted = 2'000 + wire, .sent = 1, .returned = 1}}) {
        Traffic own{GetParam()};
        own.offer_frame(1, frame());
        const std::uint64_t begin = own.start(1);
        own.device->run_until(begin + abort);
        static_cast<void>(own.recording.take());
        own.command(1, kAbort);
        own.run(100'000);
        const Entries entries = own.recording.take();
        EXPECT_TRUE(std::ranges::contains(entries, halted(begin + halted_at, 1))) << abort;
        EXPECT_EQ(std::ranges::contains(entries, discard(begin + halted_at, 1, 0)), returned == 0);
        EXPECT_EQ(std::ranges::contains(entries, Observed::notify, &Entry::kind), returned == 1);
        EXPECT_EQ(own.cable.frames.size(), sent);
        EXPECT_EQ(own.rings.at(1).used_index(), returned);
        EXPECT_EQ(own.counter(kSent), returned);
        EXPECT_EQ(own.counter(kTransmitDiscard), 1 - returned);
        EXPECT_EQ(own.device->next_fetch(1), returned);
        EXPECT_EQ(own.peek(1, REG_Q_BYTES), returned * kLargest);

        own.command(1, kResume);
        own.run(100'000);
        EXPECT_EQ(own.cable.frames.size(), sent + 1 - returned);
        EXPECT_EQ(own.rings.at(1).used_index(), 1);
        EXPECT_EQ(own.counter(kFetched), 2 - returned);
        EXPECT_EQ(own.counter(kSent), 1);
        EXPECT_EQ(own.peek(1, REG_Q_BYTES), kLargest);
    }
}

TEST_P(QueueAbort, FrameThatWaitsForItsTurn) {
    t.offer_frame(1, frame());
    t.offer_frame(3, frame());
    t.start(1);
    const std::uint64_t begin = t.start(3);
    t.device->run_until(begin + 1'100);  // Queue 1 is on the wire, and the frame of 3 is ready.
    static_cast<void>(t.recording.take());
    const std::uint64_t time = t.command(3, kAbort);
    EXPECT_EQ(take_chains(), (Entries{discard(time, 3, 1), halted(time, 3)}));
    t.run(100'000);
    EXPECT_EQ(t.cable.frames.size(), 1);
}

/// A frame that is read, behind one that is not: the later chain goes first.
TEST_P(QueueAbort, ChainsWithoutAnOperationGoAtOnce) {
    t.latencies.set(0, DmaStep::data, 50'000);
    t.offer_frame(1, frame());
    t.offer_frame(1, frame());
    const std::uint64_t begin = t.start(1);
    t.run(2'000);
    static_cast<void>(t.recording.take());
    const std::uint64_t time = t.command(1, kAbort);
    expect_state(1, kAborting, 1);
    t.run(100'000);
    EXPECT_EQ(take_chains(),
              (Entries{discard(time, 1, 1), dma_end(begin + 50'000, 1, 0, DmaStep::data),
                       discard(begin + 50'000, 1, 0), halted(begin + 50'000, 1)}));
    EXPECT_TRUE(t.cable.frames.empty());
    EXPECT_EQ(t.device->next_fetch(1), 0);
}

/// QUE-07 with the wrap of the index. The first of two chains is returned.
TEST_P(QueueAbort, OldestDiscardedChainComesFirst) {
    Traffic own{GetParam(), 65'535};
    own.latencies.set(1, DmaStep::element, 50'000);
    own.offer_frame(1, frame());
    own.offer_frame(1, frame());
    own.start(1);
    own.run(40'000);
    EXPECT_EQ(own.rings.at(1).used_index(), 0);
    EXPECT_EQ(own.device->next_fetch(1), 1);
    own.command(1, kAbort);
    own.run(100'000);
    EXPECT_EQ(own.state(1), kHalted);
    EXPECT_EQ(own.device->next_fetch(1), 0);
    own.command(1, kResume);
    own.run(100'000);
    EXPECT_EQ(own.rings.at(1).used_index(), 1);
    EXPECT_EQ(own.rings.at(1).used(0).head, 1);
    EXPECT_EQ(own.cable.frames.size(), 3);
}

/// DEV-10 stays in ABORTING: an operation that waits for an earlier one is unfinished.
TEST_P(QueueAbort, WaitingOperationsEndWithTheEarlierOne) {
    t.latencies.set(0, DmaStep::element, kStuck);
    t.latencies.set(1, DmaStep::index, 80'000);
    t.offer_frame(1, frame());
    t.offer_frame(1, frame());
    const std::uint64_t begin = t.start(1);
    t.run(50'000);
    t.command(1, kAbort);
    expect_state(1, kAborting, 2);
    static_cast<void>(t.recording.take());
    const std::uint64_t time = t.now();
    t.device->finish_dma(0, DmaStep::element);
    t.run(200'000);
    const std::uint64_t last = begin + 1'000 + (2 * t.wire_ns(kLargest)) + 80'000;
    EXPECT_EQ(
        take_chains(),
        (Entries{late_end(time, 1, 0, DmaStep::element), late_end(time, 1, 0, DmaStep::index),
                 discard(time, 1, 0), late_end(time, 1, 1, DmaStep::element),
                 late_end(last, 1, 1, DmaStep::index), discard(last, 1, 1), halted(last, 1)}));
    EXPECT_EQ(t.rings.at(1).used_index(), 0);
}

/// QUE-09: the element is visible and the index is not.
TEST_P(QueueAbort, ElementWithoutItsIndex) {
    t.latencies.set(0, DmaStep::index, 5'000);
    const std::uint64_t buffer = t.offer_writable(0, 100);
    t.start(0);
    receive();
    t.run(3'000);
    EXPECT_EQ(t.rings.at(0).used(0).length, 72);
    t.command(0, kAbort);
    t.run(10'000);
    expect_state(0, kHalted, 0);
    EXPECT_EQ(t.rings.at(0).used_index(), 0);
    EXPECT_EQ(t.counter(kReceiveDiscard), 1);
    // The buffer takes a later frame, and the same place of the used ring.
    t.command(0, kResume);
    receive(to_address(kFactoryMac, 20));
    t.run(10'000);
    EXPECT_EQ(t.rings.at(0).used_index(), 1);
    EXPECT_EQ(t.rings.at(0).used(0).length, 32);
    EXPECT_EQ(t.ram.load<std::uint8_t>(buffer + 12), 0x02);
    EXPECT_EQ(t.counter(kDelivered), 1);
}

/// The bytes of a delivery still arrive. QUE-08: its generation is free.
TEST_P(QueueAbort, DeliveryInProgress) {
    const std::uint64_t buffer = t.offer_writable(0, 100);
    t.ram.store(buffer, kUntouched);
    t.start(0);
    receive();
    const std::uint64_t begin = t.now() - 1;
    t.device->write(at(REG_TBL_CTL), 1);
    t.device->write(at(REG_TBL_CTL), 2);
    EXPECT_EQ(t.device->peek(REG_TBL_OLDEST), 0);
    static_cast<void>(t.recording.take());
    t.command(0, kAbort);
    t.run(10'000);
    const std::uint64_t end = begin + 1'000;
    EXPECT_EQ(take_chains(),
              (Entries{dma_end(end, 0, 0, DmaStep::data),
                       about(end, Observed::guest_write, 0, 72, buffer), discard(end, 0, 0),
                       about(end, Observed::frame_end, 0, DROP_BASE + kReceiveDiscard),
                       level(end, at(REG_TBL_OLDEST), 1), halted(end, 0)}));
    EXPECT_EQ(t.ram.load<std::uint8_t>(buffer), 0);
    EXPECT_EQ(t.counter(kReceiveDiscard), 1);
    EXPECT_EQ(t.device->next_fetch(0), 0);
}

/// SYS-06: a chain that is not returned has one counter, whatever else is wrong with it.
TEST_P(QueueAbort, DiscardGoesBeforeOtherReasons) {
    for (const std::uint32_t code : {kStop, kAbort}) {
        Traffic own{GetParam()};
        static_cast<void>(own.offer_writable(0, 71));
        own.offer_frame(1, Frame(kLargest + 1));
        own.offer_frame(3, frame());
        own.device->set_link(false, 0);
        own.start(0);
        own.start(1);
        own.device->set_link(true, own.primary ? 10'000'000 : 1'000'000);
        static_cast<void>(own.device->receive(to_address(kFactoryMac), own.now(), 0));
        own.device->set_link(true, own.primary ? 10'000'000 : 1'000'000);
        own.run(1);
        own.command(0, code);
        own.command(1, code);
        own.device->set_link(false, 0);
        own.start(3);
        own.run(1'000);  // The frame is read, and its chain is on its way back.
        EXPECT_EQ(own.peek(3, REG_Q_INFLIGHT), 1);
        own.command(3, code);
        own.run(10'000);
        const std::uint32_t returned = code == kStop ? 1 : 0;
        EXPECT_EQ(own.counter(kBufferSize), returned);
        EXPECT_EQ(own.counter(kTooLong), returned);
        EXPECT_EQ(own.counter(kNoLink), returned);
        EXPECT_EQ(own.counter(kReceiveDiscard), 1 - returned);
        EXPECT_EQ(own.counter(kTransmitDiscard), 2 - (2 * returned));
        EXPECT_EQ(own.peek(3, REG_Q_BYTES), returned * kLargest);
    }
}

/// QUE-07: the slot is empty at once, and the command comes back with a new number.
TEST_P(QueueAbort, CommandInTheSlot) {
    const std::uint32_t queue = t.control();
    const std::uint64_t status = t.offer_command(std::array<std::uint8_t, 3>{0, 1, 1});
    t.ram.store(status, kUntouched);
    t.start(queue);
    t.run(5'000);
    EXPECT_EQ(t.device->peek(REG_CC_STATE), 0x30001);
    EXPECT_EQ(t.peek(queue, REG_Q_AGE_US), 0);
    t.device->write(at(REG_EV_PENDING), 0xFFFFFFFF);
    static_cast<void>(t.recording.take());
    const std::uint64_t time = t.command(queue, kAbort);
    EXPECT_EQ(t.recording.take(),
              (Entries{write(time, queue_at(queue, REG_Q_CMD), kAbort), event(time, EVENT_CTRL),
                       queue_event(time, queue), discard(time, queue, 0), halted(time, queue),
                       queue_event(time, queue)}));
    EXPECT_EQ(t.device->peek(REG_CC_STATE), 0);
    EXPECT_EQ(t.device->peek(REG_CC_SEQ), 1);
    EXPECT_EQ(t.device->next_fetch(queue), 0);
    EXPECT_EQ(t.counter(kReceiveDiscard) + t.counter(kTransmitDiscard), 0);
    t.device->write(at(REG_CC_DONE), 1);
    EXPECT_EQ(misuse(), 8);
    t.command(queue, kResume);
    t.run(5'000);
    EXPECT_EQ(t.device->peek(REG_CC_SEQ), 2);
    t.device->write(at(REG_CC_DONE), 2);
    t.run(5'000);
    EXPECT_EQ(misuse(), 0);
    EXPECT_EQ(t.ram.load<std::uint8_t>(status), 0);
    EXPECT_EQ(t.rings.at(queue).used_index(), 1);
}

/// A command whose read ends in ABORTING does not fill the slot. In STOPPING it does.
TEST_P(QueueAbort, CommandThatIsRead) {
    const std::uint32_t queue = t.control();
    for (const std::uint32_t code : {kStop, kAbort}) {
        Traffic own{GetParam()};
        static_cast<void>(own.offer_command(std::array<std::uint8_t, 3>{}));
        own.start(queue);
        own.device->write(at(REG_EV_PENDING), 0xFFFFFFFF);
        own.command(queue, code);
        own.run(5'000);
        EXPECT_EQ(own.device->peek(REG_CC_SEQ), code == kStop ? 1 : 0);
        EXPECT_EQ(own.device->peek(REG_EV_PENDING), code == kStop ? 0b1100 : 0b0100);
        EXPECT_EQ(own.state(queue), code == kStop ? kStopping : kHalted);
        if (code == kStop) {
            own.device->write(at(REG_CC_DONE), 1);
            own.run(5'000);
            EXPECT_EQ(own.state(queue), kHalted);
            EXPECT_EQ(own.rings.at(queue).used_index(), 1);
        }
    }
}

/// R6: the status byte can become visible, a used entry cannot.
TEST_P(QueueAbort, StatusByteInProgress) {
    const std::uint32_t queue = t.control();
    const std::uint64_t status = t.offer_command(std::array<std::uint8_t, 3>{});
    t.ram.store(status, kUntouched);
    t.start(queue);
    t.run(5'000);
    const std::uint64_t begin = t.now();
    t.device->write(at(REG_CC_DONE), 1 | (1U << 16U));
    static_cast<void>(t.recording.take());
    t.command(queue, kAbort);
    expect_state(queue, kAborting, 1);
    EXPECT_EQ(t.take({Observed::pending}).size(), 1);  // The slot was empty before.
    t.run(5'000);
    EXPECT_EQ(take_chains(),
              (Entries{dma_end(begin + 1'000, queue, 0, DmaStep::status),
                       about(begin + 1'000, Observed::guest_write, queue, 1, status),
                       discard(begin + 1'000, queue, 0), halted(begin + 1'000, queue)}));
    EXPECT_EQ(t.ram.load<std::uint8_t>(status), 1);
    EXPECT_EQ(t.rings.at(queue).used_index(), 0);
}

/// R5: chains that were used in STOPPING are reported by HALTED, also after ABORT and FORCE.
TEST_P(QueueAbort, ChainUsedBeforeTheAbortIsReported) {
    for (const std::uint32_t used : {0U, 1U}) {
        for (const bool force : {false, true}) {
            Traffic own{GetParam()};
            own.latencies.set(used, DmaStep::data, 50'000);
            own.offer_frame(1, frame());
            own.offer_frame(1, frame());
            own.start(1);
            own.command(1, kStop);
            own.run(40'000);
            own.command(1, kAbort);
            static_cast<void>(own.recording.take());
            std::uint64_t end = 50'000;
            if (force) {
                end = own.command(1, kForce);
            }
            own.run(20'000);
            EXPECT_EQ(own.rings.at(1).used_index(), used);
            EXPECT_EQ(own.take({Observed::notify}),
                      used == 0 ? Entries{} : Entries{about(end, Observed::notify, 1)});
        }
    }
}

/// QUE-04 and R4 for each operation: no byte, no index, no counter, no age and no state.
TEST_P(QueueAbort, FencedOperationHasNoEffect) {
    const std::uint32_t control = t.control();
    struct Case {
        std::uint32_t queue;
        DmaStep step;
    };
    for (const auto& [queue, step] :
         {Case{.queue = 0, .step = DmaStep::data}, Case{.queue = 0, .step = DmaStep::element},
          Case{.queue = 0, .step = DmaStep::index}, Case{.queue = 1, .step = DmaStep::data},
          Case{.queue = 1, .step = DmaStep::element}, Case{.queue = control, .step = DmaStep::data},
          Case{.queue = control, .step = DmaStep::status}}) {
        for (const std::uint32_t next : {kStartCommand, kResume}) {
            Traffic own{GetParam()};
            own.latencies.set(0, step, kStuck);
            static_cast<void>(own.offer_writable(0, 100));
            own.offer_frame(1, frame());
            static_cast<void>(own.offer_command(std::array<std::uint8_t, 3>{}));
            own.start(queue);
            static_cast<void>(own.device->receive(to_address(kFactoryMac), own.now(), 0));
            own.run(20'000);
            if (step == DmaStep::status) {
                own.device->write(at(REG_CC_DONE), 1);
                own.run(20'000);
            }
            EXPECT_GT(own.peek(queue, REG_Q_AGE_US), 0);
            own.command(queue, kAbort);
            EXPECT_EQ(own.state(queue), kAborting);
            static_cast<void>(own.recording.take());
            const std::uint64_t time = own.command(queue, kForce);
            Entries entries = own.recording.take();
            // HALTED is what the command says, so it has no `level`.
            EXPECT_FALSE(std::ranges::contains(entries, halted(time, queue)));
            EXPECT_EQ(std::ranges::count(entries, queue_event(time, queue)), 1);
            EXPECT_EQ(own.state(queue), kHalted);
            EXPECT_EQ(own.peek(queue, REG_Q_AGE_US), 0);
            EXPECT_EQ(own.device->next_fetch(queue), 0);
            if (next == kStartCommand) {
                own.command(queue, kRelease);
            }
            own.command(queue, next);
            static_cast<void>(own.device->receive(to_address(kFactoryMac), own.now(), 0));
            own.run(500);
            static_cast<void>(own.recording.take());

            const std::vector<std::uint8_t> memory = own.ram.read(GuestRam::BASE, GuestRam::SIZE);
            const std::uint64_t late = own.now();
            own.device->finish_dma(0, step);
            EXPECT_EQ(own.recording.take(), Entries{late_end(late, queue, 0, step)});
            EXPECT_EQ(own.ram.read(GuestRam::BASE, GuestRam::SIZE), memory);
            EXPECT_EQ(own.peek(queue, REG_Q_INFLIGHT), 1);
            own.device->finish_dma(0, step);
            EXPECT_TRUE(has_fault(own.recording.take()));  // It is over.
            own.run(50'000);
            if (queue != control) {
                EXPECT_EQ(own.rings.at(queue).used_index(), 1);
            } else {
                EXPECT_EQ(own.device->peek(REG_CC_SEQ), step == DmaStep::data ? 1 : 2);
            }
        }
    }
}

/// A fenced operation does not wait for an earlier one, and nobody waits for it.
TEST_P(QueueAbort, FencedOperationsEndByTheirOwnLatency) {
    t.latencies.set(0, DmaStep::element, kStuck);
    t.latencies.set(1, DmaStep::index, 80'000);
    t.offer_frame(1, frame());
    t.offer_frame(1, frame());
    t.start(1);
    t.run(50'000);
    t.command(1, kAbort);
    static_cast<void>(t.recording.take());
    const std::uint64_t time = t.command(1, kForce);
    EXPECT_EQ(take_chains(), (Entries{discard(time, 1, 0), discard(time, 1, 1),
                                      late_end(time, 1, 0, DmaStep::index),
                                      late_end(time, 1, 1, DmaStep::element)}));
    const std::uint64_t resumed = t.command(1, kResume);
    t.run(200'000);
    const std::uint64_t wire = t.wire_ns(kLargest);
    EXPECT_EQ(t.take({Observed::used_index}),
              (Entries{about(resumed + 2'000 + wire, Observed::used_index, 1, 1, 2),
                       about(resumed + 2'000 + (2 * wire), Observed::used_index, 1, 2, 3)}));
}

/// FORCE does not wait for the wire. The frame leaves, and once more after RESUME.
TEST_P(QueueAbort, ForceWithAFrameOnTheWire) {
    t.offer_frame(1, frame());
    t.offer_frame(3, to_address(kFactoryMac));
    const std::uint64_t begin = t.start(1);
    t.run(1'000);
    t.command(1, kAbort);
    expect_state(1, kAborting, 1);
    t.command(1, kForce);
    expect_state(1, kHalted, 0);
    EXPECT_EQ(t.counter(kTransmitDiscard), 1);
    t.command(1, kResume);
    t.start(3);
    t.run(100'000);
    ASSERT_EQ(t.cable.frames.size(), 3);
    const std::uint64_t left = begin + 1'000 + t.wire_ns(kLargest);
    EXPECT_EQ(t.cable.frames.front(), (Cable::Sent{.time_ns = left, .frame = frame()}));
    EXPECT_EQ(t.take({Observed::frame_sent}).front(),
              about(left, Observed::frame_sent, 1, kLargest, 0));
    EXPECT_EQ(t.counter(kTransmitDiscard), 1);
    EXPECT_EQ(t.counter(kSent), 2);
    EXPECT_EQ(t.counter(kFetched), 3);
    EXPECT_EQ(t.rings.at(1).used_index(), 1);
}

/// The row of the handoff: chains 4, 5 and 6 are in flight at next index 7. The frame of the
/// first has left, and its element never ends.
TEST(QueueForce, ThreeChainsAreFetchedAgain) {
    Traffic t{Profile::primary, 4};
    t.latencies.set(0, DmaStep::element, kStuck);
    t.latencies.set(1, DmaStep::data, kStuck);
    std::vector<Frame> frames;
    for (std::uint8_t number = 0; number < 3; ++number) {
        frames.push_back(to_address(kFactoryMac));
        frames.back().back() = number;
        t.offer_frame(1, frames.back());
    }
    t.start(1);
    t.run(20'000);
    EXPECT_EQ(t.device->next_fetch(1), 7);
    EXPECT_EQ(t.cable.frames.size(), 1);
    t.command(1, kAbort);
    EXPECT_EQ(t.state(1), kAborting);
    EXPECT_EQ(t.peek(1, REG_Q_INFLIGHT), 2);  // Nothing was in progress for the third.
    t.command(1, kForce);
    EXPECT_EQ(t.state(1), kHalted);
    EXPECT_EQ(t.device->next_fetch(1), 4);
    t.command(1, kResume);
    t.run(20'000);
    EXPECT_EQ(t.counter(kFetched), 6);
    EXPECT_EQ(t.counter(kTransmitDiscard), 3);
    EXPECT_EQ(t.counter(kSent), 3);
    ASSERT_EQ(t.cable.frames.size(), 4);
    for (std::size_t sent = 0; sent < 3; ++sent) {
        EXPECT_EQ(t.cable.frames.at(sent + 1).frame, frames.at(sent));
    }
    EXPECT_EQ(t.rings.at(1).used_index(), 7);
    t.command(1, kStop);
    EXPECT_EQ(t.device->next_fetch(1), 7);  // What FORCE has discarded counts once.
}

/// QUE-07: the slot is emptied by both commands, whatever has filled it in between.
TEST_P(QueueAbort, InjectedCommandInTheSlot) {
    const std::uint32_t queue = t.control();
    t.latencies.set(0, DmaStep::data, kStuck);
    static_cast<void>(t.offer_command(std::array<std::uint8_t, 3>{}));
    t.start(queue);
    for (const std::uint32_t code : {kAbort, kForce}) {
        t.device->post_command(std::array<std::uint8_t, 3>{});
        EXPECT_NE(t.device->peek(REG_CC_STATE), 0);
        t.command(queue, code);
        EXPECT_EQ(t.device->peek(REG_CC_STATE), 0);
    }
    EXPECT_EQ(t.state(queue), kHalted);
}

/// An operation that the chain does not have cannot end, fenced or not.
TEST_P(QueueAbort, OtherOperationOfAFencedChain) {
    t.latencies.set(0, DmaStep::data, kStuck);
    t.offer_frame(1, frame());
    t.start(1);
    t.command(1, kAbort);
    t.command(1, kForce);
    static_cast<void>(t.recording.take());
    t.device->finish_dma(0, DmaStep::index);
    EXPECT_TRUE(has_fault(t.recording.take()));
    t.device->finish_dma(0, DmaStep::data);
    EXPECT_EQ(take_chains(), (Entries{late_end(t.now(), 1, 0, DmaStep::data)}));
}

/// SYS-05: a reset completes over an operation that never ends, and the end writes nothing.
TEST_P(QueueAbort, ResetWithStuckOperation) {
    t.latencies.set(0, DmaStep::data, kStuck);
    const std::uint64_t buffer = t.offer_writable(0, 100);
    t.ram.store(buffer, kUntouched);
    t.start(0);
    receive();
    t.device->request_reset();
    t.command(0, kAbort);
    t.device->write(at(REG_RESET_DONE), 1);
    EXPECT_EQ(misuse(), 4);
    t.command(0, kForce);
    t.command(0, kRelease);
    t.device->write(at(REG_RESET_DONE), 1);
    EXPECT_EQ(misuse(), 0);
    t.device->finish_dma(0, DmaStep::data);
    t.run(10'000);
    EXPECT_EQ(t.ram.load<std::uint8_t>(buffer), kUntouched);
    EXPECT_EQ(t.take({Observed::guest_write, Observed::notify, Observed::fault}), Entries{});
}

}  // namespace
}  // namespace nic
