// The life of a TX chain: limiter, DMA, wire and return. Times are worked out by hand. The
// comments name them for the primary profile.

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
constexpr std::uint32_t kRun = 1;
constexpr std::uint32_t kError = 5;

// Counters.
constexpr std::uint32_t kFetched = 11;
constexpr std::uint32_t kSent = 12;
constexpr std::uint32_t kTooLong = 13;
constexpr std::uint32_t kNoLink = 14;

Frame frame_of_size(std::size_t size) { return to_address(kFactoryMac, size); }

class Transmit : public EachTraffic {
  public:
    /// Times of the entries of one kind since the last take.
    [[nodiscard]] std::vector<std::uint64_t> times(Observed kind, std::uint64_t since) {
        std::vector<std::uint64_t> found;
        for (const Entry& entry : t.take({kind})) {
            found.push_back(entry.time_ns - since);
        }
        return found;
    }
    using Times = std::vector<std::uint64_t>;

    /// Starts the queue with an empty ring.
    void started(std::uint32_t queue) {
        t.start(queue);
        t.run(1'000);
        static_cast<void>(t.recording.take());
    }
};

INSTANTIATE_TEST_SUITE_P(Queues, Transmit, testing::Values(Profile::primary, Profile::small),
                         profile_name);

TEST_P(Transmit, OneFrame) {
    started(1);
    const Frame frame = frame_of(Ipv4{});
    Frame largest = frame;
    largest.resize(kLargest, 0x5A);
    t.offer_frame(1, largest);
    const std::uint64_t begin = t.now();
    const std::uint64_t sent = begin + 1'000 + t.wire_ns(kLargest);  // 2,215.
    const std::uint64_t end = sent + 1'000;                          // 3,215.
    const std::uint64_t used = t.rings.at(1).setup().used;
    t.device->ring_doorbell(1);
    EXPECT_EQ(t.peek(1, REG_Q_INFLIGHT), 1);
    EXPECT_EQ(t.device->next_fetch(1), 1);
    t.device->run_until(end);
    EXPECT_EQ(t.rings.at(1).used_index(), 0);
    t.run_through(end);
    EXPECT_EQ(
        t.recording.take(),
        (Entries{
            about(begin, Observed::available_index, 1, 1), about(begin, Observed::fetch, 1, 0, 0),
            dma_begin(begin, 1, 0, DmaStep::data), about(begin, Observed::available_index, 1, 1),
            dma_end(begin + 1'000, 1, 0, DmaStep::data),
            about(sent, Observed::frame_sent, 1, kLargest, 0),
            dma_begin(sent, 1, 0, DmaStep::element), dma_begin(sent, 1, 0, DmaStep::index),
            dma_end(end, 1, 0, DmaStep::element), about(end, Observed::guest_write, 1, 8, used + 4),
            about(end, Observed::used_element, 1, 0, 0), dma_end(end, 1, 0, DmaStep::index),
            about(end, Observed::guest_write, 1, 2, used + 2),
            about(end, Observed::used_index, 1, 1, 0), about(end, Observed::available_flags, 1, 0),
            about(end, Observed::notify, 1), about(end, Observed::available_index, 1, 1)}));
    EXPECT_EQ(t.cable.frames, (std::vector<Cable::Sent>{{.time_ns = sent, .frame = largest}}));
    EXPECT_EQ(t.rings.at(1).used_index(), 1);
    EXPECT_EQ(t.rings.at(1).used(0).length, 0);  // RNG-04.
    EXPECT_EQ(t.counter(kFetched), 1);
    EXPECT_EQ(t.counter(kSent), 1);
    EXPECT_EQ(t.peek(1, REG_Q_BYTES), kLargest);
    EXPECT_EQ(t.peek(1, REG_Q_INFLIGHT), 0);
}

TEST_P(Transmit, BytesAreReadWhenTheOperationEnds) {
    started(1);
    const Frame frame = frame_of_size(60);
    const std::uint64_t place = t.offer_frame(1, Frame(60, 0xEE));
    t.device->ring_doorbell(1);
    t.run(999);
    t.ram.write(place, frame);
    t.run(10'000);
    ASSERT_EQ(t.cable.frames.size(), 1);
    EXPECT_EQ(t.cable.frames.front().frame, frame);
}

/// DEV-07: a slow read holds up the frame behind it, but not its read.
TEST_P(Transmit, FramesOfOneQueueKeepTheirOrder) {
    t.latencies.set(0, DmaStep::data, 200'000);
    t.offer_frame(1, frame_of_size(kLargest));
    t.offer_frame(1, frame_of_size(kLargest));
    const std::uint64_t begin = t.start(1);
    t.run(300'000);
    const Entries entries = t.recording.take();
    EXPECT_TRUE(std::ranges::contains(entries, dma_end(begin + 1'000, 1, 1, DmaStep::data)));
    const std::uint64_t first = 200'000 + t.wire_ns(kLargest);  // 201,215.
    const std::uint64_t second = first + t.wire_ns(kLargest);   // 202,430.
    ASSERT_EQ(t.cable.frames.size(), 2);
    EXPECT_EQ(t.cable.frames.front().time_ns, begin + first);
    EXPECT_EQ(t.cable.frames.back().time_ns, begin + second);
    EXPECT_TRUE(std::ranges::contains(entries,
                                      about(begin + first + 1'000, Observed::used_index, 1, 1, 0)));
    EXPECT_TRUE(std::ranges::contains(
        entries, about(begin + second + 1'000, Observed::used_index, 1, 2, 1)));
}

TEST_P(Transmit, ThirdFrameWaitsForTokens) {
    struct Case {
        std::uint32_t rate;
        std::uint64_t waits;
    };
    for (const auto& [rate, waits] :
         {Case{.rate = 9'765, .waits = 1'243'626}, Case{.rate = 9'766, .waits = 1'243'498},
          Case{.rate = 976, .waits = 12'442'623}}) {
        Traffic own{GetParam()};
        own.write(1, REG_Q_RATE, rate);
        for (int frame = 0; frame < 3; ++frame) {
            own.offer_frame(1, frame_of_size(kLargest));
        }
        const std::uint64_t begin = own.start(1);
        own.run(500'000);
        EXPECT_EQ(own.take({Observed::fetch}), (Entries{about(begin, Observed::fetch, 1, 0, 0),
                                                        about(begin, Observed::fetch, 1, 1, 1)}));
        EXPECT_EQ(own.peek(1, REG_Q_THROTTLED), 1);
        own.write(1, REG_Q_THROTTLED, 1);
        EXPECT_EQ(own.peek(1, REG_Q_THROTTLED), 1);
        EXPECT_EQ(own.device->next_fetch(1), 2);
        own.device->run_until(begin + waits);
        EXPECT_EQ(own.take({Observed::fetch}), Entries{});
        own.run_through(begin + waits);
        EXPECT_EQ(own.take({Observed::fetch}),
                  Entries{about(begin + waits, Observed::fetch, 1, 2, 2)});
        own.write(1, REG_Q_THROTTLED, 0);  // Clears nothing.
        EXPECT_EQ(own.peek(1, REG_Q_THROTTLED), 1);
        own.write(1, REG_Q_THROTTLED, 1);
        EXPECT_EQ(own.peek(1, REG_Q_THROTTLED), 0);
    }
}

TEST_P(Transmit, BucketIsFullAtStart) {
    t.write(1, REG_Q_BURST, (2 * kLargest) - 1);
    t.offer_frame(1, frame_of_size(kLargest));
    t.offer_frame(1, frame_of_size(kLargest));
    const std::uint64_t begin = t.start(1);
    EXPECT_EQ(t.peek(1, REG_Q_INFLIGHT), 1);
    // One byte is missing, which takes 8,000,000 / 9,765 = 819.2 ns.
    t.write(1, REG_Q_RATE, 9'765);
    t.run(10'000);
    EXPECT_EQ(t.take({Observed::fetch}),
              (Entries{about(begin, Observed::fetch, 1, 0, 0),
                       about(begin + 100 + 820, Observed::fetch, 1, 1, 1)}));
}

/// The chain behind a waiting one is looked at in the same moment. This one needs no tokens.
TEST_P(Transmit, QueueLooksOnBehindAWaitingChain) {
    t.write(1, REG_Q_BURST, 60);
    t.write(1, REG_Q_RATE, 9'765);
    t.offer_frame(1, frame_of_size(60));
    t.offer_frame(1, frame_of_size(60));
    t.offer_frame(1, Frame(13));
    const std::uint64_t begin = t.start(1);
    // 480,000,000 / 9,765 = 49,155.1 ns.
    const std::uint64_t release = begin + 49'156;
    t.run_through(release);
    EXPECT_EQ(t.take({Observed::fetch}), (Entries{about(begin, Observed::fetch, 1, 0, 0),
                                                  about(release, Observed::fetch, 1, 1, 1),
                                                  about(release, Observed::fetch, 1, 2, 2)}));
}

/// A waiting chain is kept as it was, and nothing behind it is looked at.
TEST_P(Transmit, WaitingChainIsNotReadAgain) {
    t.write(1, REG_Q_BURST, 0);
    const Frame frame = frame_of_size(60);
    t.offer_frame(1, frame);
    t.start(1);
    static_cast<void>(t.recording.take());
    t.rings.at(1).describe(0, {.address = 1, .length = 1, .flags = kIndirect});
    t.device->ring_doorbell(1);
    EXPECT_EQ(t.take({Observed::available_index}), Entries{});
    t.write(1, REG_Q_BURST, 60);
    t.write(1, REG_Q_RATE, 1'000'000);
    t.run(10'000);
    ASSERT_EQ(t.cable.frames.size(), 1);
    EXPECT_EQ(t.cable.frames.front().frame, frame);
}

/// The queue does not look while every place is taken.
TEST_P(Transmit, BadChainBehindAFullQueue) {
    for (std::uint32_t frame = 0; frame < t.places(); ++frame) {
        t.offer_frame(1, frame_of_size(60));
    }
    const std::uint64_t begin = t.start(1);
    t.rings.at(1).offer(Traffic::RING);  // RNG-11.
    static_cast<void>(t.recording.take());
    t.device->ring_doorbell(1);
    EXPECT_EQ(t.recording.take(), Entries{});
    const std::uint64_t first_end = begin + 1'000 + t.wire_ns(60) + 1'000;
    t.device->run_until(first_end);
    EXPECT_EQ(t.peek(1, REG_Q_STATE), kRun);
    t.run_through(first_end);
    EXPECT_EQ(t.peek(1, REG_Q_STATE), kError);
    EXPECT_EQ(
        t.take({Observed::level, Observed::pending}),
        (Entries{level(first_end, queue_at(1, REG_Q_ERR), 2),
                 level(first_end, queue_at(1, REG_Q_STATE), kError), queue_event(first_end, 1)}));
    t.run(100'000);
    EXPECT_EQ(t.rings.at(1).used_index(), t.places());
    EXPECT_EQ(t.counter(kSent), t.places());
    EXPECT_EQ(t.peek(1, REG_Q_INFLIGHT), 0);
    EXPECT_EQ(t.device->next_fetch(1), t.places());
    t.device->ring_doorbell(1);
    EXPECT_EQ(t.take({Observed::available_index}), Entries{});  // An ERROR does not look.
}

TEST_P(Transmit, BadChainBesideAFreePlace) {
    for (std::uint32_t frame = 1; frame < t.places(); ++frame) {
        t.offer_frame(1, frame_of_size(60));
    }
    t.start(1);
    t.rings.at(1).offer(Traffic::RING);
    t.device->ring_doorbell(1);
    EXPECT_EQ(t.peek(1, REG_Q_STATE), kError);
}

TEST_P(Transmit, IllegalLengthNeedsNoTokens) {
    for (const std::uint32_t bytes : {0U, 13U, 1'519U, 5'000U}) {
        Traffic own{GetParam()};
        own.write(1, REG_Q_BURST, 0);
        own.offer_frame(1, Frame(bytes));
        const std::uint64_t begin = own.start(1);
        const std::uint64_t used = own.rings.at(1).setup().used;
        own.device->run_until(begin + 1'000);
        EXPECT_EQ(own.rings.at(1).used_index(), 0);
        own.run(1);
        EXPECT_EQ(own.take({Observed::fetch, Observed::dma_begin, Observed::dma_end,
                            Observed::guest_write, Observed::frame_sent}),
                  (Entries{about(begin, Observed::fetch, 1, 0, 0),
                           dma_begin(begin, 1, 0, DmaStep::element),
                           dma_begin(begin, 1, 0, DmaStep::index),
                           dma_end(begin + 1'000, 1, 0, DmaStep::element),
                           about(begin + 1'000, Observed::guest_write, 1, 8, used + 4),
                           dma_end(begin + 1'000, 1, 0, DmaStep::index),
                           about(begin + 1'000, Observed::guest_write, 1, 2, used + 2)}));
        EXPECT_EQ(own.rings.at(1).used(0).length, 0);
        EXPECT_EQ(own.counter(kFetched), 1);
        EXPECT_EQ(own.counter(kTooLong), 1);
        EXPECT_EQ(own.peek(1, REG_Q_BYTES), 0);
    }
    for (const std::uint32_t bytes : {14U, 1'518U}) {
        Traffic own{GetParam()};
        own.write(1, REG_Q_BURST, 0);
        own.offer_frame(1, Frame(bytes));
        own.start(1);
        EXPECT_EQ(own.counter(kFetched), 0);
        EXPECT_EQ(own.peek(1, REG_Q_THROTTLED), 1);
    }
}

/// RNG-16.
TEST_P(Transmit, HeaderMustBeComplete) {
    static_cast<void>(t.offer_readable(1, Frame(Traffic::HEADER - 1)));
    t.start(1);
    EXPECT_EQ(t.peek(1, REG_Q_STATE), kError);
    EXPECT_EQ(t.peek(1, REG_Q_ERR), 7);
    EXPECT_EQ(t.counter(kFetched), 0);
    static_cast<void>(t.offer_readable(3, Frame(Traffic::HEADER)));
    t.start(3);
    EXPECT_EQ(t.peek(3, REG_Q_STATE), kRun);
    EXPECT_EQ(t.counter(kFetched), 1);
}

TEST_P(Transmit, FrameOfSeveralBuffers) {
    const Frame bytes = joined(Frame(Traffic::HEADER), frame_of(Ipv4{}));
    const std::uint64_t place = t.place(bytes.size());
    t.ram.write(place, bytes);
    const auto rest = static_cast<std::uint32_t>(bytes.size() - 20);
    t.offer(1, {{.address = place, .length = 5},
                {.address = 1, .length = 0},  // RNG-13 does not check an empty buffer.
                {.address = place + 5, .length = 15},
                {.address = place + 20, .length = rest}});
    t.start(1);
    t.run(10'000);
    ASSERT_EQ(t.cable.frames.size(), 1);
    EXPECT_EQ(t.cable.frames.front().frame, frame_of(Ipv4{}));
}

/// BEH-04: the state at the moment at which the frame is ready.
TEST_P(Transmit, LinkDecidesWhenTheFrameIsReady) {
    struct Case {
        std::uint64_t down;
        std::uint64_t up;
        bool sent;
    };
    for (const auto& [down, up, sent] : {Case{.down = 500, .up = 1'000, .sent = true},
                                         Case{.down = 500, .up = 1'001, .sent = false},
                                         Case{.down = 1'000, .up = 5'000, .sent = false},
                                         Case{.down = 1'001, .up = 5'000, .sent = true}}) {
        Traffic own{GetParam()};
        const std::uint32_t rate = own.device->peek(REG_LINK_RATE);
        own.offer_frame(1, frame_of_size(kLargest));
        const std::uint64_t begin = own.start(1);
        own.device->run_until(begin + down);
        own.device->set_link(false, 0);
        own.device->run_until(begin + up);
        own.device->set_link(true, rate);
        own.run(100'000);
        EXPECT_EQ(own.cable.frames.size(), sent ? 1 : 0) << down;
        EXPECT_EQ(own.counter(kSent), sent ? 1 : 0);
        EXPECT_EQ(own.counter(kNoLink), sent ? 0 : 1);
        EXPECT_EQ(own.peek(1, REG_Q_BYTES), kLargest);  // DEV-08: both take tokens and count.
        EXPECT_EQ(own.rings.at(1).used_index(), 1);
    }
}

/// A frame that is read is not ready before the one in front of it has left.
TEST_P(Transmit, LinkDoesNotMatterBeforeTheTurn) {
    t.latencies.set(0, DmaStep::data, 5'000);
    t.offer_frame(1, frame_of_size(60));
    t.offer_frame(1, frame_of_size(60));
    t.start(1);
    const std::uint32_t rate = t.device->peek(REG_LINK_RATE);
    t.run(2'000);
    t.device->set_link(false, 0);
    t.run(1'000);
    t.device->set_link(true, rate);
    t.run(10'000);
    EXPECT_EQ(t.cable.frames.size(), 2);
}

TEST_P(Transmit, EveryReadyFrameIsDroppedWithoutALink) {
    t.latencies.set(0, DmaStep::data, 5'000);
    t.offer_frame(1, frame_of_size(60));
    t.offer_frame(1, frame_of_size(60));
    t.device->set_link(false, 0);
    const std::uint64_t begin = t.start(1);
    t.run(10'000);
    EXPECT_EQ(times(Observed::used_index, begin), (Times{6'000, 6'000}));
    EXPECT_EQ(t.counter(kNoLink), 2);
}

/// DEV-09.
TEST_P(Transmit, WireServesTheQueuesInTurn) {
    started(1);
    started(3);
    for (const std::uint32_t queue : {3U, 3U, 1U, 1U}) {
        t.offer_frame(queue, frame_of_size(100));
    }
    const std::uint64_t begin = t.now();
    t.device->ring_doorbell(3);
    t.device->ring_doorbell(1);
    t.run(50'000);
    const std::uint64_t wire = t.wire_ns(100);
    EXPECT_EQ(t.take({Observed::frame_sent}),
              (Entries{about(begin + 1'000 + wire, Observed::frame_sent, 1, 100, 2),
                       about(begin + 1'000 + (2 * wire), Observed::frame_sent, 3, 100, 0),
                       about(begin + 1'000 + (3 * wire), Observed::frame_sent, 1, 100, 3),
                       about(begin + 1'000 + (4 * wire), Observed::frame_sent, 3, 100, 1)}));
    // The next one after queue 3 is again queue 1, or a later queue that has nothing.
    t.offer_frame(3, frame_of_size(100));
    t.offer_frame(1, frame_of_size(100));
    t.device->ring_doorbell(3);
    t.device->ring_doorbell(1);
    t.run(50'000);
    const Entries again = t.take({Observed::frame_sent});
    ASSERT_EQ(again.size(), 2);
    EXPECT_EQ(again.front().address, 1);
}

TEST_P(Transmit, FrameKeepsTheRateOfItsBeginning) {
    t.offer_frame(1, frame_of_size(1'000));
    t.offer_frame(1, frame_of_size(1'000));
    const std::uint64_t begin = t.start(1);
    t.run_through(begin + 1'000);
    t.device->set_link(true, 3'000'000);
    t.run(50'000);
    const std::uint64_t first = 1'000 + t.wire_ns(1'000);
    // 8,000,000,000 / 3,000,000 = 2,666.7.
    EXPECT_EQ(times(Observed::frame_sent, begin), (Times{first, first + 2'667}));
}

TEST_P(Transmit, AgeOfTheOldestOperation) {
    t.latencies.set(0, DmaStep::data, 5'500);
    t.latencies.set(1, DmaStep::data, 2'000);
    t.latencies.set(0, DmaStep::index, 9'000);
    t.latencies.set(1, DmaStep::index, 20'000);
    t.offer_frame(1, frame_of_size(kLargest));
    t.offer_frame(1, frame_of_size(kLargest));
    const std::uint64_t begin = t.start(1);
    const auto age_at = [&](std::uint64_t time) {
        t.device->run_until(begin + time);
        return t.peek(1, REG_Q_AGE_US);
    };
    EXPECT_EQ(age_at(999), 0);
    EXPECT_EQ(age_at(1'000), 1);
    EXPECT_EQ(age_at(5'499), 5);
    EXPECT_EQ(age_at(5'501), 0);  // Both frames are read, and one is on the wire.
    const std::uint64_t sent = 5'500 + t.wire_ns(kLargest);
    EXPECT_EQ(age_at(sent + 8'999), 8);
    // The index of the second chain began one frame later. In the small profile it is not
    // even that far.
    EXPECT_EQ(age_at(sent + 9'001), t.places() == 8 ? 7 : 0);
}

/// DEV-10: a stuck index keeps everything behind it invisible.
TEST_P(Transmit, FinishedOutOfTurn) {
    t.latencies.set(0, DmaStep::element, kStuck);
    t.latencies.set(0, DmaStep::index, kStuck);
    t.offer_frame(1, frame_of_size(60));
    t.offer_frame(1, frame_of_size(60));
    t.start(1);
    t.run(10'000);
    static_cast<void>(t.recording.take());
    t.device->finish_dma(0, DmaStep::index);
    t.device->finish_dma(1, DmaStep::index);
    EXPECT_EQ(t.recording.take(), Entries{});
    const std::uint64_t time = t.now();
    t.device->finish_dma(0, DmaStep::element);
    t.run(1);
    EXPECT_EQ(t.take({Observed::used_element, Observed::used_index}),
              (Entries{about(time, Observed::used_element, 1, 0, 0),
                       about(time, Observed::used_index, 1, 1, 0),
                       about(time, Observed::used_element, 1, 1, 1),
                       about(time, Observed::used_index, 1, 2, 1)}));
}

TEST_P(Transmit, FinishDmaNeedsARunningOperation) {
    t.latencies.set(0, DmaStep::data, kStuck);
    t.offer_frame(1, frame_of_size(60));
    t.start(1);
    t.run(1'000'000);
    EXPECT_EQ(t.peek(1, REG_Q_AGE_US), 1'000);
    static_cast<void>(t.recording.take());
    for (const auto& [chain, step] :
         {std::pair{std::uint64_t{0}, DmaStep::element},
          std::pair{std::uint64_t{0}, DmaStep::status}, std::pair{std::uint64_t{1}, DmaStep::data},
          std::pair{std::uint64_t{0}, DmaStep{4}}}) {
        t.device->finish_dma(chain, step);
        EXPECT_EQ(t.recording.take(), Entries{fault(t.now())});
    }
    const std::uint64_t time = t.now();
    t.device->finish_dma(0, DmaStep::data);
    EXPECT_EQ(t.recording.take(), Entries{dma_end(time, 1, 0, DmaStep::data)});
    t.device->finish_dma(0, DmaStep::data);
    EXPECT_EQ(t.recording.take(), Entries{fault(time)});
    t.run(10'000);
    EXPECT_EQ(t.cable.frames.size(), 1);
}

TEST_P(Transmit, OperationsWithoutLatency) {
    t.latencies.set_all(0);
    t.offer_frame(1, frame_of_size(kLargest));
    t.offer_frame(1, frame_of_size(kLargest));
    const std::uint64_t begin = t.start(1);
    t.run(100'000);
    const std::uint64_t wire = t.wire_ns(kLargest);
    EXPECT_EQ(times(Observed::used_index, begin), (Times{wire, 2 * wire}));
}

/// RNG-03: the flags count when the used index is visible.
TEST_P(Transmit, DriverSuppressesNotifications) {
    t.offer_frame(1, frame_of_size(60));
    const std::uint64_t begin = t.start(1);
    t.device->run_until(begin + 2'000 + t.wire_ns(60));
    t.rings.at(1).suppress_notifications(true);
    static_cast<void>(t.recording.take());
    t.run(1);
    EXPECT_EQ(t.take({Observed::available_flags, Observed::notify}),
              Entries{about(t.now() - 1, Observed::available_flags, 1, 1)});
}

/// VHU-10.
TEST_P(Transmit, ChainsKeepTheMemoryOfTheirFetch) {
    const Frame frame = frame_of(Ipv4{});
    t.offer_frame(1, frame);
    t.start(1);
    GuestRam other;
    t.device->set_memory(std::array{other.region()});
    t.run(10'000);
    ASSERT_EQ(t.cable.frames.size(), 1);
    EXPECT_EQ(t.cable.frames.front().frame, frame);
    EXPECT_EQ(t.rings.at(1).used_index(), 1);
}

/// A chain that waits for tokens is fetched later, so it uses the memory of that time.
TEST_P(Transmit, WaitingChainUsesTheNewMemory) {
    t.write(1, REG_Q_BURST, 0);
    t.offer_frame(1, frame_of_size(60));
    t.start(1);
    t.ram.store<std::uint8_t>(GuestRam::BASE, 0);
    GuestRam other;
    std::ranges::copy(t.ram.at(GuestRam::BASE, GuestRam::SIZE),
                      other.at(GuestRam::BASE, GuestRam::SIZE).begin());
    t.device->set_memory(std::array{other.region()});
    t.write(1, REG_Q_BURST, 60);
    t.write(1, REG_Q_RATE, 1'000'000);
    t.run(10'000);
    EXPECT_EQ(t.cable.frames.size(), 1);
    EXPECT_EQ(t.rings.at(1).used_index(), 0);
    EXPECT_EQ(other.load<std::uint16_t>(t.rings.at(1).setup().used + 2), 1);
}

TEST_P(Transmit, WaitingChainWithoutMemory) {
    t.write(1, REG_Q_BURST, 0);
    t.offer_frame(1, frame_of_size(60));
    t.start(1);
    GuestRam rings_only{GuestRam::BASE, 9 * DriverRing::BYTES};
    t.device->set_memory(std::array{rings_only.region()});
    t.write(1, REG_Q_BURST, 60);
    t.write(1, REG_Q_RATE, 1'000'000);
    t.run(10'000);
    EXPECT_EQ(t.peek(1, REG_Q_STATE), kError);
    EXPECT_EQ(t.peek(1, REG_Q_ERR), 4);
    EXPECT_EQ(t.counter(kFetched), 0);
}

}  // namespace
}  // namespace nic
