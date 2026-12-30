#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

#include "bench.hpp"
#include "driver.hpp"
#include "host/checks/check.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/settings.h"
#include "interface/testbench.hpp"
#include "life_row.hpp"
#include "ring_driver.hpp"
#include "ring_row.hpp"
#include "rings.hpp"

// Queue commands on the device alone, where the test plays the CPU: W-QUE-09, W-QUE-14,
// W-RNG-31, W-RNG-33, W-RST-03, W-RAC-19 and frames on the wire at ABORT.
namespace directed {
namespace {

using nic::DmaStep;
using nic::Observed;
using nic::checks::CheckId;

constexpr std::uint32_t kLineRate = 10'000'000;
constexpr std::uint32_t kFloor = 9'765;
constexpr std::uint32_t kTx = 1;

class CommandRow : public Row {
  protected:
    static void offer(RingDevice& device, std::uint32_t queue, std::uint16_t head,
                      std::size_t size) {
        device.memory().offer_transmit(queue, head,
                                       numbered_frame(size, static_cast<std::uint8_t>(head)));
    }
    static std::uint32_t state(RingDevice& device, std::uint32_t queue) {
        return value(device, queue, REG_Q_STATE);
    }
    /// Without an access, so that the times of the row stay as they are.
    static std::uint32_t value(RingDevice& device, std::uint32_t queue, std::uint32_t offset) {
        return device.card().peek(REG_QUEUE_BASE + (queue * REG_QUEUE_STRIDE) + offset);
    }
    static std::uint32_t counter(RingDevice& device, std::uint32_t number) {
        return device.card().peek(0x500 + (4 * number));
    }
    static void finish(RingDevice& device) {
        device.bench().finish(
            {CheckId::harness, CheckId::registers, CheckId::ring, CheckId::chain, CheckId::count});
    }
    /// For a row without a chain.
    static void finish_without_chains(RingDevice& device) {
        device.bench().finish({CheckId::harness, CheckId::registers});
    }
};

/// One command in one state, and what becomes of the queue.
struct Pair {
    std::uint32_t state = 0;
    std::uint32_t command = 0;
    std::uint32_t after = 0;  ///< The new state. The old one for an illegal pair.
    bool legal = false;
};

std::vector<Pair> every_pair() {
    // A queue without a chain in flight halts at the command itself. In STOPPING and
    // ABORTING the queue has a stuck chain.
    const std::vector<Pair> legal = {
        {.state = kDisabled, .command = kStart, .after = kRun, .legal = true},
        {.state = kRun, .command = kStop, .after = kHalted, .legal = true},
        {.state = kError, .command = kStop, .after = kHalted, .legal = true},
        {.state = kRun, .command = kAbort, .after = kHalted, .legal = true},
        {.state = kStopping, .command = kAbort, .after = kAborting, .legal = true},
        {.state = kError, .command = kAbort, .after = kHalted, .legal = true},
        {.state = kHalted, .command = kResume, .after = kRun, .legal = true},
        {.state = kHalted, .command = kRelease, .after = kDisabled, .legal = true},
        {.state = kAborting, .command = kForce, .after = kHalted, .legal = true},
    };
    std::vector<Pair> pairs;
    for (std::uint32_t state = kDisabled; state <= kError; ++state) {
        for (std::uint32_t command = kStart; command <= kForce; ++command) {
            Pair pair{.state = state, .command = command, .after = state, .legal = false};
            for (const Pair& each : legal) {
                if (each.state == state && each.command == command) {
                    pair = each;
                }
            }
            pairs.push_back(pair);
        }
    }
    return pairs;
}

std::string bin_of(const Pair& pair) {
    constexpr std::array kStates = {"DISABLED", "RUN", "STOPPING", "ABORTING", "HALTED", "ERROR"};
    constexpr std::array kCommands = {"", "START", "STOP", "ABORT", "RESUME", "RELEASE", "FORCE"};
    return std::format("X-05 {}, {}", kStates.at(pair.state), kCommands.at(pair.command));
}

std::string pair_name(const testing::TestParamInfo<Pair>& info) {
    constexpr std::array kStates = {"Disabled", "Run", "Stopping", "Aborting", "Halted", "Error"};
    constexpr std::array kCommands = {"", "Start", "Stop", "Abort", "Resume", "Release", "Force"};
    return std::format("{}{}In{}", info.param.legal ? "Neighbor" : "",
                       kCommands.at(info.param.command), kStates.at(info.param.state));
}

class W_QUE_09 : public CommandRow, public testing::WithParamInterface<Pair> {
  protected:
    /// Brings the queue into this state by legal commands.
    static void reach(RingDevice& device, std::uint32_t wanted) {
        if (wanted == kDisabled) {
            return;
        }
        if (wanted == kStopping || wanted == kAborting) {
            device.latencies().set(kTx, DmaStep::data, kStuck);
            offer(device, kTx, 0, 60);
        } else if (wanted == kError) {
            device.memory().put(kTx, 0, 256);
            device.memory().set_available(kTx, 1);
        }
        device.start(kTx, kLineRate);
        if (wanted == kStopping || wanted == kHalted) {
            device.write(kTx, REG_Q_CMD, kStop);
        } else if (wanted == kAborting) {
            device.write(kTx, REG_Q_CMD, kAbort);
        }
    }
    /// Reads what the firmware would have read, clears the pending bit, writes the command.
    static void issue(RingDevice& device, std::uint32_t command) {
        (void)device.bench().read(REG_HOST_STATE);
        (void)device.read(kTx, REG_Q_STATE);
        (void)device.read(kTx, REG_Q_HOST);
        device.bench().write(REG_QUEUE_PENDING, 1U << kTx);
        device.mark();
        device.write(kTx, REG_Q_CMD, command);
    }
    static void expect_illegal(RingDevice& device, std::uint32_t kept) {
        EXPECT_EQ(state(device, kTx), kept);
        EXPECT_EQ(device.bench().read(REG_QUEUE_PENDING) & (1U << kTx), 0U);
        EXPECT_EQ(device.bench().read(REG_ERR_STICKY), 1U);
        EXPECT_EQ(device.record().count(Observed::refused), 1U);
        // The bit has done its work, and the end of the record has none open.
        device.bench().write(REG_ERR_STICKY, 1);
    }
};

TEST_P(W_QUE_09, Pair) {
    const Pair& pair = GetParam();
    RingDevice device;
    reach(device, pair.state);
    trigger(state(device, kTx) == pair.state, "the queue is in the state of the pair");
    issue(device, pair.command);
    if (pair.legal) {
        EXPECT_EQ(state(device, kTx), pair.after);
        EXPECT_EQ(device.bench().read(REG_QUEUE_PENDING) & (1U << kTx), 1U << kTx);
        EXPECT_EQ(device.bench().read(REG_ERR_STICKY), 0U);
        EXPECT_EQ(device.record().count(Observed::refused), 0U);
    } else {
        expect_illegal(device, pair.state);
    }
    if (const std::uint32_t last = state(device, kTx); last == kStopping || last == kAborting) {
        device.card().finish_dma(0, DmaStep::data);
        device.run_for(10 * kMicrosecond);
        EXPECT_EQ(state(device, kTx), kHalted);
    } else if (pair.after == kRun && pair.state == kDisabled) {
        device.run_for(10 * kMicrosecond);
    }
    finish_without_chains(device);
    // No firmware that is right issues 25 of these pairs, so this row is their witness.
    EXPECT_GE(device.card().queue_coverage().bins().at(bin_of(pair)), 1U);
}

INSTANTIATE_TEST_SUITE_P(, W_QUE_09, testing::ValuesIn(every_pair()), pair_name);

/// START and RESUME need more than the state.
class W_QUE_09_Host : public W_QUE_09 {};

TEST_F(W_QUE_09_Host, NeighborStartWithBoth) {
    RingDevice device;
    trigger(value(device, kTx, REG_Q_HOST) == 1, "the host enables the queue, with DRIVER_OK");
    issue(device, kStart);
    EXPECT_EQ(state(device, kTx), kRun);
    EXPECT_EQ(device.bench().read(REG_ERR_STICKY), 0U);
    device.run_for(10 * kMicrosecond);
    finish_without_chains(device);
}

TEST_F(W_QUE_09_Host, StartWithoutHostEnable) {
    RingDevice device;
    device.card().set_host_enable(kTx, false);
    trigger(value(device, kTx, REG_Q_HOST) == 0, "the host does not enable the queue");
    issue(device, kStart);
    expect_illegal(device, kDisabled);
    finish_without_chains(device);
}

TEST_F(W_QUE_09_Host, ResumeWithoutHostEnable) {
    RingDevice device;
    reach(device, kHalted);
    device.card().set_host_enable(kTx, false);
    trigger(state(device, kTx) == kHalted, "a halted queue that the host does not enable");
    issue(device, kResume);
    expect_illegal(device, kHalted);
    finish_without_chains(device);
}

TEST_F(W_QUE_09_Host, StartWithoutDriverOk) {
    RingDevice device;
    device.card().request_reset();
    trigger((device.card().peek(REG_HOST_STATE) & 2U) == 0, "DRIVER_OK is clear");
    issue(device, kStart);
    expect_illegal(device, kDisabled);
    finish_without_chains(device);
}

TEST_F(W_QUE_09_Host, ResumeWithoutDriverOk) {
    RingDevice device;
    reach(device, kHalted);
    device.card().request_reset();
    trigger(state(device, kTx) == kHalted, "a halted queue without DRIVER_OK");
    issue(device, kResume);
    expect_illegal(device, kHalted);
    finish_without_chains(device);
}

class W_QUE_14 : public CommandRow {
  protected:
    /// START fills the bucket at any rate, so the first two frames always leave.
    static void prepare(RingDevice& device, std::uint32_t rate) {
        for (std::uint16_t head = 0; head < 3; ++head) {
            offer(device, kTx, head, 1'518);
        }
        device.start(kTx, rate);
        device.run_to(100 * kMicrosecond);
    }
};

TEST_F(W_QUE_14, WaitingFrameHoldsNothing) {
    RingDevice device;
    prepare(device, 0);
    trigger(value(device, kTx, REG_Q_THROTTLED) == 1, "a frame that waits for tokens");
    EXPECT_EQ(value(device, kTx, REG_Q_INFLIGHT), 0U);
    EXPECT_EQ(value(device, kTx, REG_Q_AGE_US), 0U);
    EXPECT_EQ(device.read(kTx, REG_Q_THROTTLED), 1U);
    device.write(kTx, REG_Q_THROTTLED, 1);
    EXPECT_EQ(device.read(kTx, REG_Q_THROTTLED), 1U);
    device.write(kTx, REG_Q_CMD, kStop);
    EXPECT_EQ(state(device, kTx), kHalted);
    // The frame was still held behind the clear.
    EXPECT_EQ(value(device, kTx, REG_Q_THROTTLED), 1U);
    EXPECT_EQ(device.card().next_fetch(kTx), 2U);
    EXPECT_EQ(value(device, kTx, REG_Q_INFLIGHT), 0U);
    device.run_for(10 * kMillisecond);
    EXPECT_EQ(device.record().times(Observed::fetch, kTx), (Times{0, 0}));
    EXPECT_EQ(device.memory().used(kTx), 2U);
    EXPECT_EQ(counter(device, kFetched), 2U);
    EXPECT_EQ(counter(device, kDiscardedToSend), 0U);
    finish(device);
}

TEST_F(W_QUE_14, NeighborFloorRate) {
    RingDevice device;
    prepare(device, kFloor);
    trigger(value(device, kTx, REG_Q_THROTTLED) == 1, "the same with 9,765 kbit/s");
    device.run_to(2 * kMillisecond);
    EXPECT_EQ(device.record().times(Observed::fetch, kTx), (Times{0, 0, 1'243'626}));
    EXPECT_EQ(device.record().times(Observed::frame_sent, kTx), (Times{2'215, 3'430, 1'245'841}));
    device.write(kTx, REG_Q_CMD, kStop);
    EXPECT_EQ(state(device, kTx), kHalted);
    EXPECT_EQ(device.card().next_fetch(kTx), 3U);
    finish(device);
}

/// STOP and ABORT with nothing in flight are two changes at one time: the state of the command,
/// then HALTED. The second one sets the bit that the first has lost.
TEST_F(W_QUE_14, LostEventWithNothingInFlight) {
    for (const std::uint32_t command : {kStop, kAbort}) {
        RingDevice device;
        offer(device, kTx, 0, 60);
        device.start(kTx, kLineRate);
        device.run_for(10'000);
        trigger(value(device, kTx, REG_Q_INFLIGHT) == 0, "nothing is in flight");
        device.bench().write(REG_QUEUE_PENDING, 1U << kTx);
        device.card().lose_next(EVENT_QUEUE);
        device.mark();
        device.write(kTx, REG_Q_CMD, command);
        trigger(device.record().count(Observed::lost) == 1, "the bit of the command is lost");
        EXPECT_EQ(state(device, kTx), kHalted);
        EXPECT_EQ(device.bench().read(REG_QUEUE_PENDING) & (1U << kTx), 1U << kTx);
        finish(device);
    }
}
/// With a chain in flight HALTED comes later, and so does the bit. FORCE is one change.
TEST_F(W_QUE_14, NeighborLostEventWithAChain) {
    RingDevice device;
    device.latencies().set(kTx, DmaStep::data, kStuck);
    offer(device, kTx, 0, 60);
    device.start(kTx, kLineRate);
    for (const std::uint32_t command : {kStop, kAbort, kForce}) {
        device.bench().write(REG_QUEUE_PENDING, 1U << kTx);
        device.card().lose_next(EVENT_QUEUE);
        device.mark();
        device.write(kTx, REG_Q_CMD, command);
        trigger(device.record().count(Observed::lost) == 1, "the bit of the command is lost");
        EXPECT_EQ(device.bench().read(REG_QUEUE_PENDING) & (1U << kTx), 0U);
    }
    EXPECT_EQ(state(device, kTx), kHalted);
    finish(device);
}

class W_RNG_31 : public CommandRow {
  protected:
    /// Two frames empty the bucket, a third one waits, then STOP.
    static void halt_with_an_empty_bucket(RingDevice& device) {
        for (std::uint16_t head = 0; head < 4; ++head) {
            offer(device, kTx, head, 1'518);
        }
        device.start(kTx, kFloor);
        device.run_to(5'000);
        device.write(kTx, REG_Q_CMD, kStop);
    }
    /// The record is marked at the command that runs the queue again.
    static void expect_a_full_bucket(RingDevice& device) {
        device.run_to(5'000);
        EXPECT_EQ(value(device, kTx, REG_Q_THROTTLED), 0U);
        offer(device, kTx, 4, 1'518);
        device.card().ring_doorbell(kTx);
        EXPECT_EQ(value(device, kTx, REG_Q_THROTTLED), 1U);
        device.run_to(2 * kMillisecond);
        EXPECT_EQ(device.record().values(Observed::fetch, kTx), (Values{2, 3, 4}));
        EXPECT_EQ(device.record().times(Observed::fetch, kTx), (Times{0, 0, 1'243'626}));
        EXPECT_EQ(device.record().times(Observed::frame_sent, kTx),
                  (Times{2'215, 3'430, 1'245'841}));
    }
};

TEST_F(W_RNG_31, ResumeFillsTheBucket) {
    RingDevice device;
    halt_with_an_empty_bucket(device);
    trigger(value(device, kTx, REG_Q_THROTTLED) == 1 && state(device, kTx) == kHalted,
            "a halted queue whose bucket is empty");
    EXPECT_EQ(device.card().next_fetch(kTx), 2U);
    device.mark();
    device.write(kTx, REG_Q_CMD, kResume);
    expect_a_full_bucket(device);
    EXPECT_EQ(device.memory().used(kTx), 5U);
    EXPECT_EQ(value(device, kTx, REG_Q_BYTES), 7'590U);
    finish(device);
}

TEST_F(W_RNG_31, NeighborStartAfterRelease) {
    RingDevice device;
    halt_with_an_empty_bucket(device);
    trigger(value(device, kTx, REG_Q_THROTTLED) == 1 && state(device, kTx) == kHalted,
            "the same, and then RELEASE");
    device.write(kTx, REG_Q_CMD, kRelease);
    device.card().set_host_enable(kTx, false);
    device.card().set_ring(kTx, device.memory().ring(kTx, 2));
    device.card().set_host_enable(kTx, true);
    device.start(kTx, kFloor);
    expect_a_full_bucket(device);
    EXPECT_EQ(device.memory().used(kTx), 5U);
    finish(device);
}

class W_RNG_33 : public CommandRow {
  protected:
    /// Three frames of 100 bytes, STOP right behind their fetch.
    static void stop_behind_the_fetch(RingDevice& device) {
        for (std::uint16_t head = 1; head <= 3; ++head) {
            offer(device, kTx, head, 100);
        }
        device.start(kTx, kLineRate);
        device.write(kTx, REG_Q_CMD, kStop);
    }
    static void expect_order(RingDevice& device, const Times& left, const Times& returned) {
        device.run_to(500 * kMicrosecond);
        const RingRecord record = device.record();
        EXPECT_EQ(record.times(Observed::frame_sent, kTx), left);
        EXPECT_EQ(record.times(Observed::used_index, kTx), returned);
        EXPECT_EQ(record.values(Observed::used_index, kTx), (Values{1, 2, 3}));
        ASSERT_EQ(device.cable().size(), 3U);
        for (std::uint8_t i = 0; i < 3; ++i) {
            EXPECT_EQ(device.cable()[i].bytes, numbered_frame(100, i + 1));
            EXPECT_EQ(device.memory().element(kTx, i), (Element{.head = i + 1U, .length = 0}));
        }
        EXPECT_EQ(state(device, kTx), kHalted);
        EXPECT_EQ(device.card().next_fetch(kTx), 3U);
        EXPECT_EQ(record.times(Observed::notify, kTx), (Times{returned.back()}));
        finish(device);
    }
};

TEST_F(W_RNG_33, FirstChainIsSlow) {
    RingDevice device;
    for (const DmaStep step : {DmaStep::data, DmaStep::element, DmaStep::index}) {
        device.latencies().set(kTx, 0, step, 200'000);
    }
    stop_behind_the_fetch(device);
    trigger(device.record().times(Observed::fetch, kTx).size() == 3,
            "three chains in flight, the first one slow");
    expect_order(device, {200'080, 200'160, 200'240}, {400'080, 400'080, 400'080});
}

TEST_F(W_RNG_33, NeighborAllFast) {
    RingDevice device;
    stop_behind_the_fetch(device);
    trigger(device.record().times(Observed::fetch, kTx).size() == 3, "three chains in flight");
    expect_order(device, {1'080, 1'160, 1'240}, {2'080, 2'160, 2'240});
}

class W_RST_03 : public CommandRow {
  protected:
    static void expect_refused(RingDevice& device, std::uint32_t host_state) {
        device.bench().write(REG_RESET_DONE, 1);
        EXPECT_EQ(device.bench().read(REG_HOST_STATE), host_state);
        EXPECT_EQ(device.bench().read(REG_ERR_STICKY), 4U);
        device.bench().write(REG_ERR_STICKY, 4);
    }
};

TEST_F(W_RST_03, OneQueueHalted) {
    RingDevice device;
    device.start(kTx, kLineRate);
    device.card().request_reset();
    device.write(kTx, REG_Q_CMD, kAbort);
    trigger(state(device, kTx) == kHalted, "one queue is halted, the others are off");
    expect_refused(device, 1);
    device.write(kTx, REG_Q_CMD, kRelease);
    device.bench().write(REG_RESET_DONE, 1);
    EXPECT_EQ(device.bench().read(REG_HOST_STATE), 0U);
    EXPECT_EQ(device.bench().read(REG_ERR_STICKY), 0U);
    finish_without_chains(device);
}

TEST_F(W_RST_03, NoResetRequested) {
    RingDevice device;
    trigger((device.card().peek(REG_HOST_STATE) & 1U) == 0, "no reset is requested");
    expect_refused(device, 2);
    finish_without_chains(device);
}

TEST_F(W_RST_03, NeighborAllDisabled) {
    RingDevice device;
    device.card().request_reset();
    trigger(device.card().peek(REG_HOST_STATE) == 1, "a reset with every queue off");
    device.bench().write(REG_RESET_DONE, 1);
    EXPECT_EQ(device.bench().read(REG_HOST_STATE), 0U);
    EXPECT_EQ(device.bench().read(REG_ERR_STICKY), 0U);
    // The same write once more has no request to answer.
    expect_refused(device, 0);
    finish_without_chains(device);
}

/// The end of a classification, and a change that comes just before it or just after it.
/// A frame of 64 bytes for virtqueue 0, 200,000 for each operation.
class W_RAC_19 : public CommandRow {
  protected:
    static constexpr std::uint64_t kChange = 50'000;  ///< C

    /// The classification begins at 40,000 and ends at this time. The record is marked 0.
    static std::uint64_t arrive(RingDevice& device, std::uint64_t ends) {
        device.latencies().normal_ns = 200'000;
        device.start(0, 0);
        const std::uint64_t begin = device.card().now_ns() + 40'000;
        const std::uint64_t frame =
            device.card().receive(numbered_frame(64, 0), begin, ends - 40'000);
        device.mark();
        device.run_to(kChange);
        return frame;
    }
    /// A frame whose classification begins and ends at the time of the change.
    static std::uint64_t arrive_with_the_change(RingDevice& device) {
        device.latencies().normal_ns = 200'000;
        device.start(0, 0);
        device.mark();
        const std::uint64_t frame =
            device.card().receive(numbered_frame(64, 0), device.card().now_ns() + kChange, 0);
        device.run_to(kChange);
        return frame;
    }
    void trigger_end(RingDevice& device, std::string_view what) {
        trigger(device.record().count(Observed::classify_end) == 1, what);
    }

    static void expect_delivered(RingDevice& device, std::uint64_t frame, std::uint64_t ended) {
        const RingRecord record = device.record();
        EXPECT_EQ(record.times(Observed::fetch, 0), (Times{ended}));
        EXPECT_EQ(record.times(Observed::used_index, 0), (Times{ended + 400'000}));
        EXPECT_EQ(record.times(Observed::notify, 0), (Times{ended + 400'000}));
        EXPECT_EQ(record.outcome(frame), 0U);
        EXPECT_EQ(counter(device, kDelivered), 1U);
        EXPECT_EQ(value(device, 0, REG_Q_BYTES), 64U);
        expect_bytes(device, true);
    }
    /// The bytes became visible, the chain did not come back.
    static void expect_discarded(RingDevice& device, std::uint64_t frame, std::uint64_t ended) {
        const RingRecord record = device.record();
        EXPECT_EQ(record.times(Observed::fetch, 0), (Times{ended}));
        EXPECT_EQ(record.times(Observed::discard, 0), (Times{ended + 200'000}));
        EXPECT_EQ(record.outcome(frame), kDiscard);
        EXPECT_EQ(counter(device, kDiscarded), 1U);
        expect_nothing_returned(device);
        expect_bytes(device, true);
    }
    static void expect_no_queue(RingDevice& device, std::uint64_t frame) {
        const RingRecord record = device.record();
        EXPECT_EQ(record.times(Observed::fetch, 0), Times{});
        EXPECT_EQ(record.outcome(frame), kNoQueue);
        EXPECT_EQ(counter(device, kDropQueue), 1U);
        expect_nothing_returned(device);
        expect_bytes(device, false);
    }
    static void close(RingDevice& device) {
        EXPECT_EQ(state(device, 0), kHalted);
        EXPECT_EQ(counter(device, kReceived), 1U);
        device.bench().finish({CheckId::harness, CheckId::registers, CheckId::count});
    }

  private:
    static void expect_nothing_returned(RingDevice& device) {
        EXPECT_EQ(device.memory().used(0), 0U);
        EXPECT_EQ(device.record().count(Observed::notify), 0U);
        EXPECT_EQ(counter(device, kDelivered), 0U);
        EXPECT_EQ(value(device, 0, REG_Q_BYTES), 0U);
    }
    static void expect_bytes(RingDevice& device, bool written) {
        EXPECT_EQ(device.memory().read(buffer(0, 0), 76),
                  written ? received(numbered_frame(64, 0)) : Bytes(76, 0xFF));
    }
};

class W_RAC_19_Stop : public W_RAC_19 {
  protected:
    static void stop(RingDevice& device) {
        device.write(0, REG_Q_CMD, kStop);
        device.run_to(kMillisecond);
    }
};

TEST_F(W_RAC_19_Stop, EndsBefore) {
    RingDevice device;
    const std::uint64_t frame = arrive(device, kChange - 100);
    stop(device);
    trigger_end(device, "a classification that ends 100 before STOP");
    expect_delivered(device, frame, kChange - 100);
    close(device);
}

TEST_F(W_RAC_19_Stop, EndsAtTheSameTime) {
    RingDevice device;
    const std::uint64_t frame = arrive(device, kChange);
    stop(device);
    trigger_end(device, "a classification that ends at the time of STOP");
    expect_delivered(device, frame, kChange);
    close(device);
}

TEST_F(W_RAC_19_Stop, EndsAfter) {
    RingDevice device;
    const std::uint64_t frame = arrive(device, kChange + 100);
    stop(device);
    trigger_end(device, "a classification that ends 100 after STOP");
    expect_no_queue(device, frame);
    close(device);
}

TEST_F(W_RAC_19_Stop, ArrivesAtTheSameTime) {
    RingDevice device;
    const std::uint64_t frame = arrive_with_the_change(device);
    stop(device);
    trigger_end(device, "a frame that arrives at the time of STOP");
    expect_no_queue(device, frame);
    close(device);
}

TEST_F(W_RAC_19_Stop, NeighborQueueStaysInRun) {
    RingDevice device;
    const std::uint64_t first = arrive(device, kChange - 100);
    const std::uint64_t second =
        device.card().receive(numbered_frame(64, 1), device.card().now_ns() + 100, 0);
    device.run_to(kMillisecond);
    trigger(device.record().count(Observed::classify_end) == 2, "two frames and no command");
    EXPECT_EQ(device.record().times(Observed::fetch, 0), (Times{kChange - 100, kChange + 100}));
    EXPECT_EQ(device.record().outcome(first), 0U);
    EXPECT_EQ(device.record().outcome(second), 0U);
    EXPECT_EQ(device.memory().used(0), 2U);
    EXPECT_EQ(counter(device, kDelivered), 2U);
    finish(device);
}

/// The host asks for a reset at C, and ABORT follows 1,000 later.
class W_RAC_19_Reset : public W_RAC_19 {
  protected:
    static void reset(RingDevice& device) {
        device.card().request_reset();
        device.run_to(kChange + 1'000);
        device.write(0, REG_Q_CMD, kAbort);
        device.run_to(kMillisecond);
    }
};

TEST_F(W_RAC_19_Reset, EndsBefore) {
    RingDevice device;
    const std::uint64_t frame = arrive(device, kChange - 100);
    reset(device);
    trigger_end(device, "a classification that ends 100 before RESET_REQ");
    expect_discarded(device, frame, kChange - 100);
    close(device);
}

TEST_F(W_RAC_19_Reset, EndsAtTheSameTime) {
    RingDevice device;
    const std::uint64_t frame = arrive(device, kChange);
    reset(device);
    trigger_end(device, "a classification that ends at the time of RESET_REQ");
    expect_no_queue(device, frame);
    close(device);
}

TEST_F(W_RAC_19_Reset, EndsAfter) {
    RingDevice device;
    const std::uint64_t frame = arrive(device, kChange + 100);
    reset(device);
    trigger_end(device, "a classification that ends 100 after RESET_REQ, in RUN");
    expect_no_queue(device, frame);
    close(device);
}

TEST_F(W_RAC_19_Reset, ArrivesAtTheSameTime) {
    RingDevice device;
    const std::uint64_t frame = arrive_with_the_change(device);
    reset(device);
    trigger_end(device, "a frame that arrives at the time of RESET_REQ");
    expect_no_queue(device, frame);
    close(device);
}

/// Two frames of 1,518 bytes. The first one is on the wire from 1,000 to 2,215, and the
/// second one is read and waits for it. ABORT at 1,500.
class W_RAC_01_Wire : public CommandRow {
  protected:
    static void abort_on_the_wire(RingDevice& device) {
        offer(device, kTx, 0, 1'518);
        offer(device, kTx, 1, 1'518);
        device.start(kTx, kLineRate);
        device.run_to(1'500);
        device.write(kTx, REG_Q_CMD, kAbort);
    }
    static void expect_one_frame(RingDevice& device) {
        ASSERT_EQ(device.cable().size(), 1U);
        EXPECT_EQ(device.cable()[0].bytes, numbered_frame(1'518, 0));
        EXPECT_EQ(device.record().times(Observed::frame_sent, kTx), (Times{2'215}));
        EXPECT_EQ(device.record().count(Observed::used_element), 0U);
        EXPECT_EQ(device.record().count(Observed::notify), 0U);
        EXPECT_EQ(device.memory().used(kTx), 0U);
        EXPECT_EQ(counter(device, kFetched), 2U);
        EXPECT_EQ(counter(device, kSent), 0U);
        EXPECT_EQ(counter(device, kDiscardedToSend), 2U);
        EXPECT_EQ(value(device, kTx, REG_Q_BYTES), 0U);
        device.bench().finish(
            {CheckId::harness, CheckId::registers, CheckId::chain, CheckId::count});
    }
};

TEST_F(W_RAC_01_Wire, AbortWaitsForTheFrame) {
    RingDevice device;
    abort_on_the_wire(device);
    trigger(device.record().times(Observed::fetch, kTx).size() == 2,
            "one frame on the wire and one behind it");
    EXPECT_EQ(state(device, kTx), kAborting);
    EXPECT_EQ(value(device, kTx, REG_Q_INFLIGHT), 1U);
    device.run_to(2'215);
    EXPECT_EQ(state(device, kTx), kAborting);
    device.run_to(2'216);
    EXPECT_EQ(state(device, kTx), kHalted);
    device.run_to(100 * kMicrosecond);
    EXPECT_EQ(device.record().times(Observed::discard, kTx), (Times{1'500, 2'215}));
    expect_one_frame(device);
}

TEST_F(W_RAC_01_Wire, ForceDoesNotWait) {
    RingDevice device;
    abort_on_the_wire(device);
    trigger(value(device, kTx, REG_Q_INFLIGHT) == 1, "a frame on the wire in ABORTING");
    device.write(kTx, REG_Q_CMD, kForce);
    EXPECT_EQ(state(device, kTx), kHalted);
    EXPECT_EQ(value(device, kTx, REG_Q_INFLIGHT), 0U);
    device.run_to(100 * kMicrosecond);
    EXPECT_EQ(device.record().times(Observed::discard, kTx), (Times{1'500, 1'600}));
    expect_one_frame(device);
}

/// QUE-04: an operation that has waited for an earlier one ends at FORCE, because behind it none
/// waits for another.
TEST_F(W_RAC_01_Wire, ForceEndsWhatHasWaited) {
    RingDevice device;
    device.latencies().set(kTx, 0, DmaStep::element, kStuck);
    offer(device, kTx, 0, 60);
    offer(device, kTx, 1, 60);
    device.start(kTx, kLineRate);
    device.run_to(10'000);
    trigger(value(device, kTx, REG_Q_INFLIGHT) == 2, "two chains that wait for one element");
    device.write(kTx, REG_Q_CMD, kAbort);
    EXPECT_EQ(state(device, kTx), kAborting);
    device.write(kTx, REG_Q_CMD, kForce);
    EXPECT_EQ(state(device, kTx), kHalted);
    device.run_to(20'000);
    device.card().finish_dma(0, DmaStep::element);
    device.run_to(30'000);
    // At FORCE the index of the first chain and both of the second one.
    EXPECT_EQ(device.record().times(Observed::dma_end, kTx),
              (Times{1'000, 1'000, 10'100, 10'100, 10'100, 20'000}));
    const auto ends = device.record().of(Observed::dma_end, kTx);
    EXPECT_EQ(std::ranges::count_if(
                  ends, [](const auto& entry) { return (entry.value & nic::NO_EFFECT) != 0; }),
              4);
    EXPECT_EQ(device.memory().used(kTx), 0U);
    EXPECT_EQ(counter(device, kDiscardedToSend), 2U);
    device.bench().finish({CheckId::harness, CheckId::registers, CheckId::chain, CheckId::count});
}

TEST_F(W_RAC_01_Wire, NeighborStopSendsBoth) {
    RingDevice device;
    offer(device, kTx, 0, 1'518);
    offer(device, kTx, 1, 1'518);
    device.start(kTx, kLineRate);
    device.run_to(1'500);
    device.write(kTx, REG_Q_CMD, kStop);
    trigger(value(device, kTx, REG_Q_INFLIGHT) == 2, "STOP with a frame on the wire");
    device.run_to(100 * kMicrosecond);
    EXPECT_EQ(device.record().times(Observed::frame_sent, kTx), (Times{2'215, 3'430}));
    EXPECT_EQ(device.memory().used(kTx), 2U);
    EXPECT_EQ(state(device, kTx), kHalted);
    finish(device);
}

}  // namespace
}  // namespace directed
