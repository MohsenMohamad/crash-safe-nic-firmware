// Received frames from the end of their classification to the end of their chain.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <vector>

#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/settings.h"
#include "interface/testbench.hpp"
#include "model/tests/frames.hpp"
#include "model/tests/recording.hpp"
#include "model/tests/traffic.hpp"

namespace nic {
namespace {

constexpr std::uint32_t kError = 5;

// Counters. DROP_BASE plus the number is also how a dropped frame ends.
constexpr std::uint32_t kReceived = 0;
constexpr std::uint32_t kDelivered = 1;
constexpr std::uint32_t kQueue = 6;
constexpr std::uint32_t kNoBuffer = 7;
constexpr std::uint32_t kBufferSize = 8;
constexpr std::uint32_t kRingError = 10;

// TBL_CTL.
constexpr std::uint32_t kBegin = 1;
constexpr std::uint32_t kCommit = 2;

/// The header of RNG-05: everything 0 but `num_buffers`.
Frame with_header(const Frame& frame) {
    return joined({0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0}, frame);
}

class Delivery : public EachTraffic {
  public:
    /// The end of the classification is the present time.
    static void receive(Traffic& own, const Frame& frame) {
        static_cast<void>(own.device->receive(frame, own.now(), 0));
        own.run(1);
    }
    void receive(const Frame& frame) { receive(t, frame); }
    [[nodiscard]] static Entry frame_end(std::uint64_t time_ns, std::uint32_t frame,
                                         std::uint32_t result) {
        return about(time_ns, Observed::frame_end, frame, result);
    }
    /// Sends every frame to this pair.
    void select(std::uint32_t pair) {
        t.device->write(at(REG_TBL_CTL), kBegin);
        t.device->write(setting(SET_RSS), 1U | (pair << 16U));
        t.device->write(at(REG_TBL_CTL), kCommit);
    }
};

INSTANTIATE_TEST_SUITE_P(Queues, Delivery, testing::Values(Profile::primary, Profile::small),
                         profile_name);

TEST_P(Delivery, OneFrame) {
    const Frame frame = frame_of(Ipv4{});
    const auto size = static_cast<std::uint32_t>(frame.size());
    const std::uint64_t buffer = t.offer_writable(0, 1'600);
    const std::uint64_t used = t.rings.at(0).setup().used;
    t.start(0);
    t.write(1, REG_Q_BURST, 0);  // Lets time pass.
    static_cast<void>(t.recording.take());
    const std::uint64_t begin = t.now();
    receive(frame);
    EXPECT_EQ(t.peek(0, REG_Q_INFLIGHT), 1);
    EXPECT_EQ(t.counter(kReceived), 1);
    t.device->run_until(begin + 1'000);
    EXPECT_EQ(t.ram.read(buffer, 12 + size), Frame(12 + size));  // DEV-12.
    t.run(1);
    EXPECT_EQ(t.ram.read(buffer, 12 + size), with_header(frame));
    EXPECT_EQ(t.ram.read(buffer + 12 + size, 100), Frame(100));
    t.device->run_until(begin + 2'000);
    EXPECT_EQ(t.rings.at(0).used_index(), 0);
    EXPECT_EQ(t.counter(kDelivered), 0);  // BEH-06.
    t.run(1);
    EXPECT_EQ(
        t.recording.take(),
        (Entries{about(begin, Observed::classify_begin, 0, 0),
                 about(begin, Observed::classify_end, 0, 0),
                 about(begin, Observed::available_index, 0, 1), about(begin, Observed::fetch, 0),
                 dma_begin(begin, 0, 0, DmaStep::data), dma_end(begin + 1'000, 0, 0, DmaStep::data),
                 about(begin + 1'000, Observed::guest_write, 0, 12 + size, buffer),
                 dma_begin(begin + 1'000, 0, 0, DmaStep::element),
                 dma_begin(begin + 1'000, 0, 0, DmaStep::index),
                 dma_end(begin + 2'000, 0, 0, DmaStep::element),
                 about(begin + 2'000, Observed::guest_write, 0, 8, used + 4),
                 about(begin + 2'000, Observed::used_element, 0),
                 dma_end(begin + 2'000, 0, 0, DmaStep::index),
                 about(begin + 2'000, Observed::guest_write, 0, 2, used + 2),
                 about(begin + 2'000, Observed::used_index, 0, 1),
                 about(begin + 2'000, Observed::available_flags, 0),
                 about(begin + 2'000, Observed::notify, 0), frame_end(begin + 2'000, 0, 0)}));
    EXPECT_EQ(t.rings.at(0).used(0).head, 0);
    EXPECT_EQ(t.rings.at(0).used(0).length, 12 + size);
    EXPECT_EQ(t.counter(kDelivered), 1);
    EXPECT_EQ(t.peek(0, REG_Q_BYTES), size);
    EXPECT_EQ(t.peek(0, REG_Q_INFLIGHT), 0);
}

/// DEV-10.
TEST_P(Delivery, SlowElementHoldsBackTheNextIndex) {
    t.latencies.set(0, DmaStep::element, 200'000);
    static_cast<void>(t.offer_writable(0, 100));
    static_cast<void>(t.offer_writable(0, 100));
    t.start(0);
    const std::uint64_t begin = t.now();
    receive(to_address(kFactoryMac));
    const Frame other = to_address(kFactoryMac, 64);
    static_cast<void>(t.device->receive(other, begin + 500, 0));
    t.device->run_until(begin + 201'000);
    EXPECT_EQ(t.rings.at(0).used_index(), 0);
    EXPECT_EQ(t.rings.at(0).used(1).length, 0);
    static_cast<void>(t.recording.take());
    t.run(1);
    EXPECT_EQ(t.take({Observed::used_element, Observed::used_index}),
              (Entries{about(begin + 201'000, Observed::used_element, 0, 0, 0),
                       about(begin + 201'000, Observed::used_index, 0, 1, 0),
                       about(begin + 201'000, Observed::used_element, 0, 1, 1),
                       about(begin + 201'000, Observed::used_index, 0, 2, 1)}));
    EXPECT_EQ(t.rings.at(0).used(1).length, 76);
}

TEST_P(Delivery, OneNotificationForEachChain) {
    static_cast<void>(t.offer_writable(0, 100));
    static_cast<void>(t.offer_writable(0, 100));
    t.start(0);
    t.rings.at(0).suppress_notifications(true);
    receive(to_address(kFactoryMac));
    t.run(5'000);
    EXPECT_EQ(t.take({Observed::notify}), Entries{});
    t.rings.at(0).suppress_notifications(false);
    const std::uint64_t begin = t.now();
    receive(to_address(kFactoryMac));
    t.run(5'000);
    EXPECT_EQ(t.take({Observed::notify}), Entries{about(begin + 2'000, Observed::notify, 0)});
}

TEST_P(Delivery, ChainMustHoldHeaderAndFrame) {
    for (const std::uint32_t missing : {0U, 1U}) {
        Traffic own{GetParam()};
        const std::uint64_t buffer = own.offer_writable(0, 72 - missing);
        own.start(0);
        const std::uint64_t begin = own.now();
        receive(own, to_address(kFactoryMac, 60));
        own.device->run_until(begin + 10'000);
        const bool fits = missing == 0;
        EXPECT_EQ(own.take({Observed::dma_begin, Observed::frame_end}),
                  fits ? (Entries{dma_begin(begin, 0, 0, DmaStep::data),
                                  dma_begin(begin + 1'000, 0, 0, DmaStep::element),
                                  dma_begin(begin + 1'000, 0, 0, DmaStep::index),
                                  frame_end(begin + 2'000, 0, 0)})
                       : (Entries{dma_begin(begin, 0, 0, DmaStep::element),
                                  dma_begin(begin, 0, 0, DmaStep::index),
                                  frame_end(begin + 1'000, 0, DROP_BASE + kBufferSize)}));
        EXPECT_EQ(own.rings.at(0).used_index(), 1);
        EXPECT_EQ(own.rings.at(0).used(0).length, fits ? 72 : 0);
        EXPECT_EQ(own.ram.load<std::uint8_t>(buffer + 10), fits ? 1 : 0);
        EXPECT_EQ(own.peek(0, REG_Q_BYTES), fits ? 60 : 0);
        EXPECT_EQ(own.counter(fits ? kDelivered : kBufferSize), 1);
    }
}

/// One entry for each range without a gap, in the order of the chain.
TEST_P(Delivery, FrameOverSeveralBuffers) {
    const Frame frame = frame_of(Ipv4{});
    const auto size = static_cast<std::uint32_t>(12 + frame.size());
    const std::uint64_t low = t.place(1'000);
    t.offer(0, {{.address = low + 500, .length = 5, .flags = kWrite},
                {.address = 1, .length = 0, .flags = kWrite},
                {.address = low + 505, .length = 15, .flags = kWrite},
                {.address = low, .length = 100, .flags = kWrite},
                {.address = low + 100, .length = 100, .flags = kWrite}});
    t.start(0);
    receive(frame);
    t.run(1'000);
    const std::uint64_t time = t.now() - 1;
    EXPECT_EQ(t.take({Observed::guest_write}),
              (Entries{about(time, Observed::guest_write, 0, 20, low + 500),
                       about(time, Observed::guest_write, 0, size - 20, low)}));
    EXPECT_EQ(joined(t.ram.read(low + 500, 20), t.ram.read(low, size - 20)), with_header(frame));
}

TEST_P(Delivery, DropsWithoutAChain) {
    const std::uint64_t begin = t.now();
    receive(to_address(kFactoryMac));  // Not started.
    t.start(0);
    receive(to_address(kFactoryMac));  // Started, but nothing is there.
    t.rings.at(0).offer(Traffic::RING);
    receive(to_address(kFactoryMac));  // RNG-11.
    receive(to_address(kFactoryMac));  // ERROR.
    EXPECT_EQ(t.take({Observed::frame_end, Observed::available_index}),
              (Entries{frame_end(begin, 0, DROP_BASE + kQueue),
                       about(begin + 101, Observed::available_index, 0, 0),
                       frame_end(begin + 101, 1, DROP_BASE + kNoBuffer),
                       about(begin + 102, Observed::available_index, 0, 1),
                       frame_end(begin + 102, 2, DROP_BASE + kRingError),
                       frame_end(begin + 103, 3, DROP_BASE + kQueue)}));
    EXPECT_EQ(t.peek(0, REG_Q_STATE), kError);
    EXPECT_EQ(t.peek(0, REG_Q_ERR), 2);
    EXPECT_EQ(t.counter(kReceived), 4);
    EXPECT_EQ(t.counter(kQueue), 2);
    EXPECT_EQ(t.counter(kNoBuffer), 1);
    EXPECT_EQ(t.counter(kRingError), 1);
    EXPECT_EQ(t.peek(0, REG_Q_BYTES), 0);
}

/// RNG-16: a chain that nothing can be written to.
TEST_P(Delivery, ChainWithoutAWritableByte) {
    t.offer(0, {{.address = GuestRam::BASE, .length = 100},
                {.address = GuestRam::BASE, .length = 0, .flags = kWrite}});
    t.start(0);
    receive(to_address(kFactoryMac));
    EXPECT_EQ(t.peek(0, REG_Q_ERR), 7);
    // A readable buffer in front of the writable ones does no harm. It is no place for bytes.
    const std::uint64_t place = t.place(200);
    t.offer(2, {{.address = place, .length = 100},
                {.address = place + 100, .length = 100, .flags = kWrite}});
    t.start(2);
    select(1);
    receive(to_address(kFactoryMac));
    t.run(5'000);
    EXPECT_EQ(t.rings.at(2).used(0).length, 72);
    EXPECT_EQ(t.ram.read(place, 100), Frame(100));
}

TEST_P(Delivery, PairSelectsTheQueue) {
    const std::uint32_t queue = t.queues() - 3;  // The last one that receives.
    const std::uint32_t last = queue / 2;
    static_cast<void>(t.offer_writable(queue, 100));
    t.start(0);
    t.start(queue);
    select(last);
    receive(to_address(kFactoryMac));
    t.run(5'000);
    EXPECT_EQ(t.rings.at(queue).used_index(), 1);
    // The device stores a pair that does not exist, and no queue is there for it.
    select(last + 1);
    receive(to_address(kFactoryMac));
    EXPECT_EQ(t.counter(kQueue), 1);
    EXPECT_FALSE(has_fault(t.recording.take()));
}

/// The bank is held until the chain ends, by dropped and delivered frames.
TEST_P(Delivery, GenerationIsHeldUntilTheEndOfTheChain) {
    static_cast<void>(t.offer_writable(0, 100));
    t.start(0);
    t.write(1, REG_Q_BURST, 0);
    t.latencies.set(0, DmaStep::index, 10'000);
    const std::uint64_t begin = t.now();
    receive(to_address(kFactoryMac));
    select(0);
    EXPECT_EQ(t.device->peek(REG_TBL_GEN), 1);
    EXPECT_EQ(t.device->peek(REG_TBL_OLDEST), 0);
    t.device->write(at(REG_EV_PENDING), 0xFFFFFFFF);
    t.device->run_until(begin + 11'000);
    EXPECT_EQ(t.device->peek(REG_TBL_OLDEST), 0);
    static_cast<void>(t.recording.take());
    t.run(1);
    EXPECT_EQ(t.device->peek(REG_TBL_OLDEST), 1);
    EXPECT_EQ(
        t.take({Observed::frame_end, Observed::level, Observed::pending}),
        (Entries{frame_end(begin + 11'000, 0, 0), level(begin + 11'000, at(REG_TBL_OLDEST), 1),
                 event(begin + 11'000, EVENT_TABLE)}));
}

/// Operations of any number of received chains overlap (DEV-07 limits only TX and control).
TEST_P(Delivery, EveryChainOfTheRingAtOnce) {
    for (std::uint32_t chain = 0; chain < Traffic::RING; ++chain) {
        static_cast<void>(t.offer_writable(0, 100));
        t.latencies.set(chain, DmaStep::data, kStuck);
    }
    t.start(0);
    for (std::uint32_t frame = 0; frame <= Traffic::RING; ++frame) {
        receive(to_address(kFactoryMac));
    }
    EXPECT_EQ(t.peek(0, REG_Q_INFLIGHT), Traffic::RING);
    EXPECT_EQ(t.counter(kNoBuffer), 1);
    for (std::uint32_t chain = Traffic::RING; chain-- > 0;) {
        t.device->finish_dma(chain, DmaStep::data);
        t.run(5'000);
        EXPECT_EQ(t.rings.at(0).used_index(), chain == 0 ? Traffic::RING : 0);
    }
    EXPECT_EQ(t.counter(kDelivered), Traffic::RING);
}

/// VHU-10: also the used ring is the one of the fetch.
TEST_P(Delivery, ChainsKeepTheMemoryOfTheirFetch) {
    const std::uint64_t buffer = t.offer_writable(0, 100);
    static_cast<void>(t.offer_writable(0, 100));
    t.start(0);
    receive(to_address(kFactoryMac));
    GuestRam other;
    std::ranges::copy(t.ram.at(GuestRam::BASE, GuestRam::SIZE),
                      other.at(GuestRam::BASE, GuestRam::SIZE).begin());
    t.device->set_memory(std::array{other.region()});
    receive(to_address(kFactoryMac));
    t.run(5'000);
    EXPECT_EQ(t.rings.at(0).used_index(), 1);
    EXPECT_EQ(t.ram.load<std::uint8_t>(buffer + 10), 1);
    EXPECT_EQ(other.load<std::uint8_t>(buffer + 10), 0);
    EXPECT_EQ(other.load<std::uint16_t>(t.rings.at(0).setup().used + 2), 2);
    EXPECT_EQ(other.load<std::uint8_t>(buffer + 110), 1);
}

}  // namespace
}  // namespace nic
