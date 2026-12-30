#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <string_view>
#include <vector>

#include "bench.hpp"
#include "driver.hpp"
#include "host/checks/check.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"
#include "ring_driver.hpp"
#include "ring_row.hpp"
#include "rings.hpp"
#include "traffic.hpp"

// Limiter, wire and the order of returns on the device alone: W-RNG-21, W-RNG-23 to
// W-RNG-25, W-RNG-29, W-RNG-34, W-VHU-18.
namespace directed {
namespace {

using nic::DmaStep;
using nic::Observed;
using nic::checks::CheckId;

constexpr std::uint32_t kLineRate = 10'000'000;
constexpr std::uint32_t kFloor = 9'765;

class DeviceRow : public Row {
  protected:
    static void offer(RingDevice& device, std::uint32_t queue, std::uint8_t index,
                      std::size_t size) {
        device.memory().offer_transmit(queue, index, numbered_frame(size, index));
    }
    /// The test writes START itself, so the queue runs unless the device refused it.
    void trigger_start(RingDevice& device, std::uint32_t queue, std::string_view what) {
        trigger(
            device.card().peek(REG_QUEUE_BASE + (queue * REG_QUEUE_STRIDE) + REG_Q_STATE) == kRun,
            what);
    }
    static void finish(RingDevice& device) {
        device.bench().finish(
            {CheckId::harness, CheckId::registers, CheckId::ring, CheckId::chain, CheckId::count});
    }
};

class W_RNG_21 : public DeviceRow {
  protected:
    /// Four chains before START. The third one has 5,012 readable bytes, unless it is `legal`.
    static void prepare(RingDevice& device, bool legal) {
        offer(device, 1, 0, 1'518);
        offer(device, 1, 1, 1'518);
        if (legal) {
            offer(device, 1, 2, 1'518);
        } else {
            device.memory().offer(1, 2,
                                  {{.address = 0x2C0000, .length = 5'012, .flags = 0, .next = 0}});
        }
        offer(device, 1, 3, 1'518);
    }
};

TEST_F(W_RNG_21, TooLongFrameNeedsNoTokens) {
    RingDevice device;
    prepare(device, false);
    device.start(1, kFloor);
    trigger_start(device, 1, "a frame of 5,000 bytes behind two that empty the bucket");
    device.run_to(100 * kMicrosecond);
    EXPECT_EQ(device.read(1, REG_Q_BYTES), 3'036U);
    device.run_to(2 * kMillisecond);
    const RingRecord record = device.record();
    EXPECT_EQ(record.times(Observed::fetch, 1), (Times{0, 0, 0, 1'243'626}));
    EXPECT_EQ(record.times(Observed::frame_sent, 1), (Times{2'215, 3'430, 1'245'841}));
    EXPECT_EQ(record.times(Observed::used_index, 1), (Times{3'215, 4'430, 4'430, 1'246'841}));
    EXPECT_EQ(device.card().peek(0x500 + (4 * kWrongLength)), 1U);
    EXPECT_EQ(device.read(1, REG_Q_BYTES), 4'554U);
    finish(device);
}

TEST_F(W_RNG_21, AtRateZero) {
    RingDevice device;
    prepare(device, false);
    device.start(1, 0);
    trigger_start(device, 1, "the same with rate 0");
    device.run_to(5 * kMillisecond);
    EXPECT_EQ(device.record().times(Observed::fetch, 1), (Times{0, 0, 0}));
    EXPECT_EQ(device.record().times(Observed::used_index, 1), (Times{3'215, 4'430, 4'430}));
    finish(device);
}

TEST_F(W_RNG_21, NeighborLegalLength) {
    RingDevice device;
    prepare(device, true);
    device.start(1, kFloor);
    trigger_start(device, 1, "a frame of 1,518 bytes in the third place");
    device.run_to(2 * kMillisecond);
    EXPECT_EQ(device.record().times(Observed::fetch, 1), (Times{0, 0, 1'243'626}));
    finish(device);
}

TEST_F(W_RNG_21, NeighborLegalLengthAtRateZero) {
    RingDevice device;
    prepare(device, true);
    device.start(1, 0);
    trigger_start(device, 1, "a frame of 1,518 bytes in the third place, and rate 0");
    device.run_to(5 * kMillisecond);
    EXPECT_EQ(device.record().times(Observed::fetch, 1), (Times{0, 0}));
    finish(device);
}

class W_RNG_23_Device : public DeviceRow {
  protected:
    void expect_places(nic::Profile profile, std::uint32_t rate, std::uint64_t latency_ns,
                       std::uint8_t chains, const Times& sent, const Times& returned) {
        const auto places = static_cast<std::size_t>(chains - 1);
        RingDevice device{profile};
        device.latencies().normal_ns = latency_ns;
        device.start(1, rate);
        for (std::uint8_t i = 0; i < chains; ++i) {
            offer(device, 1, i, 60);
        }
        device.mark();
        device.card().ring_doorbell(1);
        trigger_start(device, 1, "one chain more than the queue has places");
        device.run_to(1'000);
        EXPECT_EQ(device.card().peek(REG_QUEUE_BASE + REG_QUEUE_STRIDE + REG_Q_INFLIGHT), places);
        device.run_to(3 * latency_ns);
        const RingRecord record = device.record();
        Times fetches(places, 0);
        fetches.push_back(returned.front());
        EXPECT_EQ(record.times(Observed::fetch, 1), fetches);
        EXPECT_EQ(record.times(Observed::frame_sent, 1), sent);
        EXPECT_EQ(record.times(Observed::used_index, 1), returned);
        finish(device);
    }
};

TEST_F(W_RNG_23_Device, EightPlaces) {
    Times sent;
    Times returned;
    for (std::uint64_t k = 1; k <= 8; ++k) {
        sent.push_back(200'000 + (48 * k));
        returned.push_back(400'000 + (48 * k));
    }
    expect_places(nic::Profile::primary, kLineRate, 200'000, 9, sent, returned);
}

TEST_F(W_RNG_23_Device, TwoPlacesInTheSmallProfile) {
    expect_places(nic::Profile::small, 1'000'000, 4'000, 3, {4'480, 4'960}, {8'480, 8'960});
}

class W_RNG_24 : public DeviceRow {
  protected:
    struct Reads {
        std::uint32_t first = 0;
        std::uint32_t behind_clear = 0;
        bool operator==(const Reads&) const = default;
    };
    /// Reads Q_THROTTLED, clears it and reads it again.
    static Reads read_and_clear(RingDevice& device) {
        Reads reads;
        reads.first = device.read(1, REG_Q_THROTTLED);
        device.write(1, REG_Q_THROTTLED, 1);
        reads.behind_clear = device.read(1, REG_Q_THROTTLED);
        return reads;
    }
};

TEST_F(W_RNG_24, HeldFrame) {
    RingDevice device;
    for (std::uint8_t i = 0; i < 3; ++i) {
        offer(device, 1, i, 1'518);
    }
    device.start(1, kFloor);
    trigger_start(device, 1, "three frames of 1,518 bytes");
    device.run_to(1'000);
    EXPECT_EQ(read_and_clear(device), (Reads{.first = 1, .behind_clear = 1}));
    device.run_to(1'300'000);
    EXPECT_EQ(read_and_clear(device), (Reads{.first = 1, .behind_clear = 0}));
    EXPECT_EQ(device.record().times(Observed::frame_sent, 1), (Times{2'215, 3'430, 1'245'841}));
    finish(device);
}

/// DEV-11: the queue does not look at its ring while a frame waits for tokens.
TEST_F(W_RNG_24, BrokenRingBehindTheHeldFrame) {
    RingDevice device;
    for (std::uint8_t i = 0; i < 3; ++i) {
        offer(device, 1, i, 1'518);
    }
    device.start(1, kFloor);
    trigger_start(device, 1, "three frames of 1,518 bytes");
    device.run_to(1'000);
    device.memory().set_available(1, 303);
    device.card().ring_doorbell(1);
    const auto look = [&device](std::uint32_t offset) {
        return device.card().peek(REG_QUEUE_BASE + REG_QUEUE_STRIDE + offset);
    };
    EXPECT_EQ(look(REG_Q_STATE), 1U);
    EXPECT_EQ(device.read(1, REG_Q_THROTTLED), 1U);
    device.run_to(1'300'000);
    EXPECT_EQ(look(REG_Q_STATE), 5U);
    EXPECT_EQ(look(REG_Q_ERR), 1U);
    EXPECT_EQ(device.record().times(Observed::fetch, 1), (Times{0, 0, 1'243'626}));
    EXPECT_EQ(device.memory().used(1), 3U);
    finish(device);
}

TEST_F(W_RNG_24, NeighborTwoFrames) {
    RingDevice device;
    for (std::uint8_t i = 0; i < 2; ++i) {
        offer(device, 1, i, 1'518);
    }
    device.start(1, kFloor);
    trigger_start(device, 1, "two frames of 1,518 bytes");
    device.run_to(1'000);
    EXPECT_EQ(read_and_clear(device), (Reads{.first = 0, .behind_clear = 0}));
    device.run_to(1'300'000);
    EXPECT_EQ(read_and_clear(device), (Reads{.first = 0, .behind_clear = 0}));
    finish(device);
}

class W_RNG_25 : public DeviceRow {
  protected:
    /// Four frames in each of these queues, and all doorbells at one time.
    static void send_from(RingDevice& device, std::initializer_list<std::uint32_t> queues) {
        for (const std::uint32_t queue : queues) {
            device.start(queue, kLineRate, 6'072);
        }
        for (const std::uint32_t queue : queues) {
            for (std::uint8_t i = 0; i < 4; ++i) {
                offer(device, queue, i, 1'518);
            }
        }
        device.mark();
        for (const std::uint32_t queue : queues) {
            device.card().ring_doorbell(queue);
        }
        device.run_to(100 * kMicrosecond);
    }
};

TEST_F(W_RNG_25, FourQueuesTakeTurns) {
    RingDevice device;
    send_from(device, {1, 3, 5, 7});
    trigger_start(device, 7, "sixteen frames of four queues");
    struct Left {
        std::uint64_t time_ns = 0;
        std::uint32_t queue = 0;
        bool operator==(const Left&) const = default;
    };
    std::vector<Left> expected;
    for (std::uint32_t k = 1; k <= 16; ++k) {
        expected.push_back(
            {.time_ns = 1'000 + (std::uint64_t{1'215} * k), .queue = 1 + (2 * ((k - 1) % 4))});
    }
    std::vector<Left> seen;
    for (const std::uint32_t queue : {1U, 3U, 5U, 7U}) {
        EXPECT_EQ(device.record().times(Observed::fetch, queue), (Times{0, 0, 0, 0}));
        for (const std::uint64_t time_ns : device.record().times(Observed::frame_sent, queue)) {
            seen.push_back({.time_ns = time_ns, .queue = queue});
        }
    }
    std::ranges::sort(seen, {}, &Left::time_ns);
    EXPECT_EQ(seen, expected);
    const Times returned = device.record().times(Observed::used_index, 7);
    ASSERT_EQ(returned.size(), 4U);
    EXPECT_EQ(returned.back(), 21'440U);
    finish(device);
}

TEST_F(W_RNG_25, NeighborOneQueue) {
    RingDevice device;
    send_from(device, {5});
    trigger_start(device, 5, "four frames of one queue");
    EXPECT_EQ(device.record().times(Observed::frame_sent, 5), (Times{2'215, 3'430, 4'645, 5'860}));
    finish(device);
}

class W_RNG_29 : public DeviceRow {
  protected:
    void expect_fetches(bool lower, const Times& fetches) {
        RingDevice device;
        device.start(1, kFloor, 1'250'000);
        if (lower) {
            device.write(1, REG_Q_BURST, 3'036);
        }
        for (std::uint8_t i = 0; i < 3; ++i) {
            offer(device, 1, i, 1'518);
        }
        device.mark();
        device.card().ring_doorbell(1);
        trigger_start(device, 1, "a bucket of 1,250,000 bytes at START");
        device.run_to(2 * kMillisecond);
        EXPECT_EQ(device.record().times(Observed::fetch, 1), fetches);
        finish(device);
    }
};

TEST_F(W_RNG_29, LowerBurstCutsTheBucket) { expect_fetches(true, {0, 0, 1'243'626}); }
TEST_F(W_RNG_29, NeighborBurstStays) { expect_fetches(false, {0, 0, 0}); }

class W_RNG_34 : public DeviceRow {
  protected:
    void expect_returns(std::uint64_t element_ns, std::uint64_t returned_ns) {
        RingDevice device;
        device.start(0, 0);
        device.latencies().set(0, 0, DmaStep::element, element_ns);
        const Bytes before = device.memory().read(used_ring(0), 6 + (8 * 256));
        device.mark();
        for (std::uint8_t i = 0; i < 2; ++i) {
            device.card().receive(numbered_frame(64, i), device.card().now_ns(), 0);
        }
        device.run_to(1'001);
        trigger_start(device, 0, "two frames at one time");
        const auto in_flight = [&] { return device.card().peek(REG_QUEUE_BASE + REG_Q_INFLIGHT); };
        EXPECT_EQ(in_flight(), 2U);
        for (std::uint32_t i = 0; i < 2; ++i) {
            EXPECT_EQ(device.memory().read(buffer(0, i), 76),
                      received(numbered_frame(64, static_cast<std::uint8_t>(i))));
        }
        device.run_to(returned_ns);
        EXPECT_EQ(device.memory().read(used_ring(0), before.size()), before);
        device.run_to(300 * kMicrosecond);
        EXPECT_EQ(device.record().times(Observed::used_index, 0),
                  (Times{returned_ns, returned_ns}));
        EXPECT_EQ(device.record().values(Observed::used_index, 0), (Values{1, 2}));
        EXPECT_EQ(in_flight(), 0U);
        finish(device);
    }
};

TEST_F(W_RNG_34, SecondWaitsForTheFirst) { expect_returns(200'000, 201'000); }
TEST_F(W_RNG_34, NeighborBothFast) { expect_returns(1'000, 2'000); }

class W_VHU_18 : public DeviceRow {
  protected:
    /// The memory is replaced by a copy at another place, `replaced_ns` after the first frame.
    void expect_two_memories(std::uint64_t data_ns, const Times& returned) {
        RingDevice device;
        device.start(0, 0);
        device.latencies().set(0, 0, DmaStep::data, data_ns);
        device.mark();
        device.card().receive(numbered_frame(64, 0), device.card().now_ns(), 0);
        device.run_to(50'000);
        GuestMemory copy = device.memory();
        device.card().set_memory(copy.regions());
        device.card().receive(numbered_frame(64, 1), device.card().now_ns(), 0);
        device.run_to(300 * kMicrosecond);
        trigger_start(device, 0, "new memory between two frames");
        EXPECT_EQ(device.record().times(Observed::used_index, 0), returned);
        const Bytes untouched(76, 0xFF);
        const Bytes first = received(numbered_frame(64, 0));
        const Bytes second = received(numbered_frame(64, 1));
        const Element of_first{.head = 0, .length = 76};
        const Element of_second{.head = 1, .length = 76};
        EXPECT_EQ(device.memory().read(buffer(0, 0), 76), first);
        EXPECT_EQ(device.memory().read(buffer(0, 1), 76), untouched);
        EXPECT_EQ(device.memory().element(0, 0), of_first);
        EXPECT_EQ(device.memory().element(0, 1), Element{});
        EXPECT_EQ(device.memory().used(0), 1U);
        // The copy has what was there when it was made.
        const bool in_flight = returned.front() > 50'000;
        EXPECT_EQ(copy.read(buffer(0, 0), 76), in_flight ? untouched : first);
        EXPECT_EQ(copy.element(0, 0), in_flight ? Element{} : of_first);
        EXPECT_EQ(copy.read(buffer(0, 1), 76), second);
        EXPECT_EQ(copy.element(0, 1), of_second);
        EXPECT_EQ(copy.used(0), 2U);
        finish(device);
    }
};

TEST_F(W_VHU_18, ChainInFlight) { expect_two_memories(200'000, {201'000, 201'000}); }
TEST_F(W_VHU_18, NeighborReturnedBefore) { expect_two_memories(1'000, {2'000, 52'000}); }

}  // namespace
}  // namespace directed
