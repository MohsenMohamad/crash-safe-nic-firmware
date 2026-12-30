#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "bench.hpp"
#include "driver.hpp"
#include "host/checks/journal.hpp"
#include "host/checks/spec.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/settings.h"
#include "interface/testbench.hpp"
#include "life_row.hpp"
#include "ring_driver.hpp"
#include "ring_row.hpp"
#include "rings.hpp"
#include "traffic.hpp"

// A reset by the host, alone and against everything that a queue may be doing: W-RST-01,
// W-RST-02, W-RST-06, W-RST-08, W-RST-09, W-RST-11, W-RAC-01, W-RAC-02, W-RAC-04,
// W-RAC-06, W-RAC-10, W-RAC-11, W-RAC-14, W-RAC-21.
namespace directed {
namespace {

namespace spec = nic::checks::spec;
using nic::DmaStep;
using nic::Observed;

constexpr std::uint32_t kRx = 0;
constexpr std::uint32_t kTx = 1;
constexpr std::uint32_t kControlQueue = 8;
constexpr std::uint32_t kQueues = 9;
constexpr std::uint64_t kLongDma = 200'000;
constexpr std::uint64_t kResetBound = 40 * kMillisecond;
constexpr std::uint32_t kWithoutEffect = nic::NO_EFFECT;

class ResetRow : public LifeRow {
  protected:
    /// Starts S3 with four queue pairs. TBL_GEN is 1 then.
    static void four_pairs(RingDriver& driver) { EXPECT_EQ(driver.command(set_pairs(4)), kOk); }
    static void request(RingDriver& driver) { driver.card().request_reset(); }
    /// Every queue was aborted and released once, but for these that were not running.
    static void expect_all_released(const RingDriver& driver, std::size_t aborts = kQueues) {
        EXPECT_EQ(total(driver, kAbort), aborts);
        EXPECT_EQ(total(driver, kRelease), std::size_t{kQueues});
        EXPECT_EQ(total(driver, kStop), 0U);
    }
    /// Nothing reaches the driver behind this time.
    static void expect_silence_since(const RingDriver& driver, std::uint64_t time_ns) {
        for (const nic::Observation& entry : driver.record().all()) {
            if (entry.time_ns < driver.marked_ns() + time_ns) {
                continue;
            }
            EXPECT_TRUE(entry.kind != Observed::used_element &&
                        entry.kind != Observed::used_index && entry.kind != Observed::notify &&
                        entry.kind != Observed::available_flags &&
                        entry.kind != Observed::frame_sent && entry.kind != Observed::fetch)
                << "entry at " << entry.time_ns - driver.marked_ns() << " ns";
        }
    }
    /// The settings of docs/spec/host-interface.md, Reset, with this address.
    static void expect_reset_values(RingDriver& driver, const Address& address = kFactory) {
        const auto word = [&](std::uint32_t offset) { return driver.card().active_word(offset); };
        EXPECT_EQ(word(SET_RX_MODE), 0U);
        EXPECT_EQ(word(SET_PAIRS), 1U);
        EXPECT_EQ(word(SET_UNICAST_COUNT), 0U);
        EXPECT_EQ(word(SET_MULTICAST_COUNT), 0U);
        EXPECT_EQ(word(SET_RSS) & 1U, 0U);
        for (std::uint32_t i = 0; i < 16; ++i) {
            EXPECT_EQ(word(SET_COALESCING + (4 * i)), 0U) << "coalescing word " << i;
        }
        for (std::uint32_t i = 0; i < 128; ++i) {
            EXPECT_EQ(word(SET_VLAN + (4 * i)), 0U) << "VLAN word " << i;
        }
        EXPECT_EQ(word(SET_MAC_LOW), std::uint32_t{address[0]} | (std::uint32_t{address[1]} << 8U) |
                                         (std::uint32_t{address[2]} << 16U) |
                                         (std::uint32_t{address[3]} << 24U));
        EXPECT_EQ(word(SET_MAC_HIGH),
                  std::uint32_t{address[4]} | (std::uint32_t{address[5]} << 8U));
        EXPECT_EQ(driver.card().peek(REG_HOST_STATE), 0U);
        for (std::uint32_t queue = 0; queue < kQueues; ++queue) {
            EXPECT_EQ(driver.queue_value(queue, REG_Q_STATE), kDisabled);
            EXPECT_EQ(driver.queue_value(queue, REG_Q_INFLIGHT), 0U);
        }
    }
    /// A stuck chain in each of the nine queues, with four queue pairs.
    static void stick_everywhere(RingDriver& driver) {
        four_pairs(driver);
        for (std::uint32_t queue = 0; queue < kQueues; ++queue) {
            driver.latencies().set(queue, DmaStep::data, kStuck);
        }
        for (const Flow flow : {Flow::f1, Flow::f2, Flow::f3, Flow::f6}) {
            driver.receive(packet(flow));
        }
        for (const std::uint32_t queue : {1U, 3U, 5U, 7U}) {
            driver.offer(queue, numbered_frame(60, 0));
            driver.doorbell(queue);
        }
        driver.post(add_vlan(5));
        driver.run_for(10 * kMicrosecond);
    }
    static std::uint32_t in_flight(RingDriver& driver) {
        std::uint32_t queues = 0;
        for (std::uint32_t queue = 0; queue < kQueues; ++queue) {
            queues += driver.queue_value(queue, REG_Q_INFLIGHT);
        }
        return queues;
    }
};

// Race R1

class W_RAC_01 : public ResetRow {
  protected:
    static constexpr std::uint64_t kRequest = 50'000;  ///< t0

    /// Five chains whose data takes 200,000: queues 0, 4, 1, 3 and 8.
    static std::vector<std::uint64_t> begin(RingDriver& driver) {
        four_pairs(driver);
        for (std::uint32_t queue = 0; queue < kQueues; ++queue) {
            driver.latencies().set(queue, DmaStep::data, kLongDma);
        }
        driver.mark();
        const std::vector frames = {driver.receive(packet(Flow::f1)),
                                    driver.receive(packet(Flow::f2))};
        driver.offer(1, numbered_frame(60, 0));
        driver.doorbell(1);
        driver.offer(3, numbered_frame(60, 0));
        driver.doorbell(3);
        driver.post(add_vlan(5));
        driver.run_to(kRequest);
        return frames;
    }
};

TEST_F(W_RAC_01, FiveChainsInFlight) {
    RingDriver driver;
    const std::vector frames = begin(driver);
    trigger(in_flight(driver) == 5, "a reset with five chains in flight");
    request(driver);
    driver.run_to(kMillisecond);
    expect_all_released(driver);
    EXPECT_EQ(total(driver, kForce), 0U);
    // The first pass aborts all, and the next one releases the four queues without a chain.
    const PassRecord host = pass_of(driver, 0, kAbort);
    EXPECT_EQ(host.event, EVENT_HOST);
    for (const Command& each : commands(driver)) {
        const bool busy = each.queue == 8 || each.queue == 4 || each.queue == 3 || each.queue <= 1;
        if (each.command == kAbort) {
            EXPECT_LT(each.time_ns, kRequest + (100 * kMicrosecond)) << "queue " << each.queue;
        } else if (busy) {
            EXPECT_GT(each.time_ns, kLongDma) << "queue " << each.queue;
        } else {
            EXPECT_LT(each.time_ns, kRequest + (200 * kMicrosecond)) << "queue " << each.queue;
        }
    }
    EXPECT_EQ(pass_of(driver, 0, kRelease).queues, 0x11BU);
    for (const std::uint32_t queue : {0U, 1U, 3U, 4U, 8U}) {
        EXPECT_EQ(driver.record().times(Observed::discard, queue), (Times{kLongDma}));
        EXPECT_EQ(commands_in(pass_of(driver, 0, kRelease), queue), (Values{kRelease}));
    }
    EXPECT_FALSE(pass_of(driver, 0, kRelease).written(spec::reg(REG_RESET_DONE)).empty());
    expect_one_reset(driver, kRequest + kResetBound);
    // The bytes of both frames arrived, the element and the index did not.
    EXPECT_EQ(driver.memory().read(buffer(0, 0), 72), received(packet(Flow::f1)));
    EXPECT_EQ(driver.memory().read(buffer(4, 0), 72), received(packet(Flow::f2)));
    EXPECT_EQ(driver.record().outcome(frames[0]), kDiscard);
    EXPECT_EQ(driver.record().outcome(frames[1]), kDiscard);
    expect_silence_since(driver, kRequest);
    for (const std::uint32_t queue : {0U, 1U, 3U, 4U}) {
        EXPECT_EQ(driver.memory().used(queue), 0U);
    }
    EXPECT_EQ(driver.memory().used(kControlQueue), 1U);
    EXPECT_EQ(driver.card().peek(REG_ERR_STICKY), 0U);
    EXPECT_EQ(written(driver, REG_CC_DONE), Values{});
    EXPECT_EQ(driver.counter(kDelivered), 0U);
    EXPECT_EQ(driver.counter(kDiscarded), 2U);
    EXPECT_EQ(driver.counter(kFetched), 2U);
    EXPECT_EQ(driver.counter(kSent), 0U);
    EXPECT_EQ(driver.counter(kDiscardedToSend), 2U);
    EXPECT_EQ(driver.generation(), 2U);
    expect_reset_values(driver);
    driver.finish();
}

TEST_F(W_RAC_01, FramesDuringTheReset) {
    RingDriver driver;
    begin(driver);
    request(driver);
    std::vector<std::uint64_t> late = {driver.receive(packet(Flow::f1))};
    driver.run_to(kRequest + 100'000);
    late.push_back(driver.receive(packet(Flow::f1)));
    driver.run_to(kMillisecond);
    EXPECT_EQ(write_times(driver, REG_RESET_DONE).size(), 1U);
    late.push_back(driver.receive(packet(Flow::f1)));
    driver.run_for(10 * kMicrosecond);
    trigger(driver.record().count(Observed::classify_end) == 5, "three frames behind RESET_REQ");
    for (const std::uint64_t frame : late) {
        EXPECT_EQ(driver.record().outcome(frame), kNoQueue);
    }
    EXPECT_EQ(driver.counter(kDropQueue), 3U);
    EXPECT_EQ(driver.record().of(Observed::fetch, 0).size(), 1U);
    driver.finish();
}

TEST_F(W_RAC_01, NewChainBehindTheRequest) {
    RingDriver driver;
    begin(driver);
    bool rung = false;
    before_command(driver, 5, kAbort, [&] {
        driver.offer(5, numbered_frame(60, 0));
        driver.doorbell(5);
        rung = true;
    });
    request(driver);
    driver.run_to(kMillisecond);
    trigger(rung, "a chain with its doorbell between RESET_REQ and ABORT");
    EXPECT_EQ(driver.record().of(Observed::fetch, 5).size(), 0U);
    EXPECT_EQ(driver.record().of(Observed::available_index, 5).size(), 0U);
    EXPECT_EQ(driver.counter(kFetched), 2U);
    expect_all_released(driver);
    driver.finish();
}

TEST_F(W_RAC_01, BadRingBehindTheRequest) {
    RingDriver driver;
    begin(driver);
    bool rung = false;
    std::uint32_t state = 0;
    before_command(driver, 5, kAbort, [&] {
        driver.memory().put(5, 0, 256);
        driver.memory().set_available(5, 1);
        driver.doorbell(5);
        state = driver.queue_value(5, REG_Q_STATE);
        rung = true;
    });
    request(driver);
    driver.run_to(kMillisecond);
    trigger(rung, "a bad ring with its doorbell between RESET_REQ and ABORT");
    EXPECT_EQ(state, kRun);
    EXPECT_EQ(driver.record().of(Observed::available_index, 5).size(), 0U);
    EXPECT_EQ(driver.queue_value(5, REG_Q_ERR), 0U);
    EXPECT_EQ(commands(driver, 5), (Values{kAbort, kRelease}));
    EXPECT_EQ(driver.card().peek(REG_ERR_STICKY), 0U);
    driver.finish();
}

TEST_F(W_RAC_01, NeighborNothingInFlight) {
    RingDriver driver;
    four_pairs(driver);
    driver.mark();
    request(driver);
    trigger(in_flight(driver) == 0, "a reset without a chain");
    driver.run_to(kMillisecond);
    expect_all_released(driver);
    const PassRecord last = pass_of(driver, 0, kRelease);
    for (std::uint32_t queue = 0; queue < kQueues; ++queue) {
        EXPECT_EQ(commands_in(last, queue), (Values{kRelease}));
    }
    EXPECT_FALSE(last.written(spec::reg(REG_RESET_DONE)).empty());
    expect_one_reset(driver, kMillisecond);
    EXPECT_EQ(driver.generation(), 2U);
    expect_reset_values(driver);
    driver.finish();
}

/// The write of the used index ends inside the pass that aborts the queue.
struct LastOperation {
    std::uint32_t queue = 0;
    bool behind_abort = false;
};

std::string operation_name(const testing::TestParamInfo<LastOperation>& info) {
    std::string_view queue = "Control";
    if (info.param.queue != kControlQueue) {
        queue = info.param.queue == kRx ? "Receive" : "Transmit";
    }
    return std::format("{}Ends{}Abort", queue, info.param.behind_abort ? "Behind" : "Before");
}

class W_RAC_01_End : public ResetRow, public testing::WithParamInterface<LastOperation> {
  protected:
    static void begin(RingDriver& driver, std::uint32_t queue) {
        driver.latencies().set(queue, DmaStep::index, kStuck);
        driver.mark();
        if (queue == kRx) {
            driver.receive(numbered_frame(64, 0));
        } else if (queue == kTx) {
            driver.offer(kTx, numbered_frame(60, 0));
            driver.doorbell(kTx);
        } else {
            driver.post(add_vlan(5));
        }
        driver.run_to(100 * kMicrosecond);
    }
    static void expect_returned(RingDriver& driver, std::uint32_t queue, std::uint64_t abort_ns) {
        EXPECT_EQ(driver.record().times(Observed::used_index, queue), (Times{abort_ns}));
        EXPECT_EQ(driver.record().times(Observed::available_flags, queue), (Times{abort_ns}));
        EXPECT_EQ(driver.record().times(Observed::notify, queue), (Times{abort_ns}));
        EXPECT_EQ(driver.memory().used(queue), 1U);
        EXPECT_EQ(driver.counter(kDelivered), queue == kRx ? 1U : 0U);
        EXPECT_EQ(driver.counter(kSent), queue == kTx ? 1U : 0U);
        EXPECT_EQ(driver.counter(kDiscarded) + driver.counter(kDiscardedToSend), 0U);
        EXPECT_EQ(driver.queue_value(queue, REG_Q_BYTES), queue == kRx   ? 64U
                                                          : queue == kTx ? 60U
                                                                         : 0U);
    }
    static void expect_discarded(RingDriver& driver, std::uint32_t queue, std::uint64_t abort_ns) {
        EXPECT_EQ(driver.record().times(Observed::used_index, queue), Times{});
        EXPECT_EQ(driver.record().times(Observed::notify, queue), Times{});
        EXPECT_EQ(driver.record().times(Observed::discard, queue), (Times{abort_ns}));
        EXPECT_EQ(last(driver.record().values(Observed::dma_end, queue)),
                  static_cast<std::uint32_t>(DmaStep::index) + kWithoutEffect);
        EXPECT_EQ(driver.memory().used(queue), 0U);
        EXPECT_EQ(driver.counter(kDelivered) + driver.counter(kSent), 0U);
        EXPECT_EQ(driver.counter(kDiscarded), queue == kRx ? 1U : 0U);
        EXPECT_EQ(driver.counter(kDiscardedToSend), queue == kTx ? 1U : 0U);
        EXPECT_EQ(driver.queue_value(queue, REG_Q_BYTES), 0U);
    }
};

TEST_P(W_RAC_01_End, UsedIndex) {
    const auto [queue, behind_abort] = GetParam();
    RingDriver driver;
    begin(driver, queue);
    trigger(driver.queue_value(queue, REG_Q_INFLIGHT) == 1, "a used index at the time of ABORT");
    const std::uint32_t slow = queue;
    const auto act = [&] { driver.finish_dma(slow, 0, DmaStep::index); };
    if (behind_abort) {
        after_command(driver, queue, kAbort, act);
    } else {
        before_command(driver, queue, kAbort, act);
    }
    request(driver);
    driver.run_to(kMillisecond);
    const std::uint64_t abort_ns = time_of(driver, queue, kAbort);
    if (behind_abort) {
        expect_discarded(driver, queue, abort_ns);
    } else {
        expect_returned(driver, queue, abort_ns);
    }
    expect_all_released(driver);
    EXPECT_EQ(total(driver, kForce), 0U);
    EXPECT_EQ(driver.card().peek(REG_ERR_STICKY), 0U);
    expect_one_reset(driver, kMillisecond);
    expect_reset_values(driver);
    driver.finish();
}

INSTANTIATE_TEST_SUITE_P(
    , W_RAC_01_End,
    testing::Values(LastOperation{.queue = kRx, .behind_abort = false},
                    LastOperation{.queue = kRx, .behind_abort = true},
                    LastOperation{.queue = kTx, .behind_abort = false},
                    LastOperation{.queue = kTx, .behind_abort = true},
                    LastOperation{.queue = kControlQueue, .behind_abort = false},
                    LastOperation{.queue = kControlQueue, .behind_abort = true}),
    operation_name);

// Race R2

/// One frame of 60 bytes in virtqueue 1 whose data sticks, and the reset at the mark.
class W_RAC_02 : public ResetRow {
  protected:
    static void begin(RingDriver& driver) {
        driver.latencies().set(kTx, 0, DmaStep::data, kStuck);
        driver.offer(kTx, numbered_frame(60, 0));
        driver.doorbell(kTx);
        driver.run_for(10 * kMicrosecond);
        driver.mark();
        request(driver);
    }
    static void expect_counted_once(RingDriver& driver) {
        EXPECT_EQ(driver.counter(kFetched), 1U);
        EXPECT_EQ(driver.counter(kSent), 0U);
        EXPECT_EQ(driver.counter(kDiscardedToSend), 1U);
        EXPECT_EQ(driver.record().of(Observed::discard, kTx).size(), 1U);
        EXPECT_EQ(driver.cable().size(), 0U);
        EXPECT_EQ(driver.memory().used(kTx), 0U);
        EXPECT_EQ(driver.record().count(Observed::notify), 0U);
        EXPECT_EQ(driver.card().peek(REG_ERR_STICKY), 0U);
        expect_all_released(driver);
        expect_reset_values(driver);
        driver.finish();
    }
    /// The pass at the deadline does everything that is left.
    static void expect_the_last_pass(const RingDriver& driver, const Values& of_the_queue) {
        const PassRecord last = pass_of(driver, kTx, kForce);
        EXPECT_EQ(last.event, EVENT_TIMER);
        EXPECT_EQ(commands_in(last, kTx), (Values{kForce, kRelease}));
        EXPECT_EQ(last.written(spec::reg(REG_TBL_CTL)), (Values{1, 3, 2}));
        EXPECT_EQ(last.written(spec::reg(REG_RESET_DONE)).size(), 1U);
        EXPECT_EQ(commands(driver, kTx), of_the_queue);
        expect_at_deadline(driver, kTx, kForce);
        expect_one_reset(driver, kResetBound);
    }
};

TEST_F(W_RAC_02, NeverEnds) {
    RingDriver driver;
    begin(driver);
    driver.run_to(kResetBound);
    trigger(driver.record().of(Observed::dma_end, kTx).empty(), "an operation that never ends");
    expect_the_last_pass(driver, {kAbort, kForce, kRelease});
    expect_counted_once(driver);
}

TEST_F(W_RAC_02, EndsBehindForce) {
    RingDriver driver;
    begin(driver);
    after_command(driver, kTx, kForce, [&] { driver.finish_dma(kTx, 0, DmaStep::data); });
    driver.run_to(kResetBound);
    trigger(driver.record().of(Observed::dma_end, kTx).size() == 1, "an end behind FORCE");
    EXPECT_EQ(driver.record().values(Observed::dma_end, kTx), (Values{kWithoutEffect}));
    expect_the_last_pass(driver, {kAbort, kForce, kRelease});
    expect_counted_once(driver);
}

TEST_F(W_RAC_02, EndsBehindTheReset) {
    RingDriver driver;
    begin(driver);
    driver.run_to(kResetBound);
    driver.finish_dma(kTx, 0, DmaStep::data);
    trigger(driver.record().of(Observed::dma_end, kTx).size() == 1, "an end behind RESET_DONE");
    driver.run_for(kMillisecond);
    EXPECT_EQ(driver.record().values(Observed::dma_end, kTx), (Values{kWithoutEffect}));
    expect_the_last_pass(driver, {kAbort, kForce, kRelease});
    expect_counted_once(driver);
}

TEST_F(W_RAC_02, EndsAtForce) {
    RingDriver driver;
    begin(driver);
    before_command(driver, kTx, kForce, [&] { driver.finish_dma(kTx, 0, DmaStep::data); });
    driver.run_to(kResetBound);
    trigger(driver.record().of(Observed::dma_end, kTx).size() == 1,
            "an end between the read of ABORTING and FORCE");
    EXPECT_EQ(driver.record().values(Observed::dma_end, kTx), (Values{0}));
    expect_the_last_pass(driver, {kAbort, refused(kForce, 13), kRelease});
    expect_no_trace_of_misuse(driver);
    expect_counted_once(driver);
}

TEST_F(W_RAC_02, NeighborEndsBeforeTheDeadline) {
    RingDriver driver;
    begin(driver);
    driver.run_to(kMillisecond);
    const std::uint64_t ended =
        first_read_ns(driver, kTx, kAborting) + kDeadline - (200 * kMicrosecond);
    driver.run_to(ended);
    trigger(driver.queue_value(kTx, REG_Q_STATE) == kAborting, "an end 200 us before the deadline");
    driver.finish_dma(kTx, 0, DmaStep::data);
    driver.run_for(100 * kMicrosecond);
    EXPECT_EQ(commands(driver, kTx), (Values{kAbort, kRelease}));
    EXPECT_EQ(pass_of(driver, kTx, kRelease).event, EVENT_QUEUE);
    expect_one_reset(driver, ended + (100 * kMicrosecond));
    expect_counted_once(driver);
}

// Race R4

/// A stuck chain in virtqueues 0 and 1, a reset, and a new driver on the same buffers.
class W_RAC_04 : public ResetRow {
  protected:
    static void stick(RingDriver& driver) {
        driver.latencies().set(kRx, 0, DmaStep::data, kStuck);
        driver.latencies().set(kTx, 0, DmaStep::data, kStuck);
        driver.latencies().set(kRx, 1, DmaStep::data, kLongDma);
        driver.latencies().set(kTx, 1, DmaStep::data, kLongDma);
        driver.receive(numbered_frame(64, 0));
        driver.offer(kTx, numbered_frame(60, 0));
        driver.doorbell(kTx);
        driver.run_for(10 * kMicrosecond);
        driver.mark();
        request(driver);
    }
    /// The new driver marks the buffer, and a frame comes right after START of virtqueue 0.
    static void new_driver(RingDriver& driver) {
        driver.mark();
        driver.connect_again({.prepare = [](GuestMemory& memory) {
            memory.write(buffer(kRx, 0), Bytes(kReceiveBytes, 0xEE));
            memory.offer_transmit(kTx, 0, numbered_frame(60, 1));
        }});
        after_command(driver, kRx, kStart, [&] { driver.receive(numbered_frame(64, 1)); });
    }
    static void end_the_old_ones(RingDriver& driver) {
        driver.finish_dma(kRx, 0, DmaStep::data);
        driver.finish_dma(kTx, 0, DmaStep::data);
    }
    static void expect_only_the_new_ones(RingDriver& driver) {
        EXPECT_EQ(driver.memory().read(buffer(kRx, 0), 100), Bytes(100, 0xEE));
        EXPECT_EQ(driver.queue_value(kRx, REG_Q_INFLIGHT), 1U);
        EXPECT_EQ(driver.queue_value(kTx, REG_Q_INFLIGHT), 1U);
        driver.run_to(kMillisecond);
        EXPECT_EQ(driver.memory().read(buffer(kRx, 0), 76), received(numbered_frame(64, 1)));
        for (const std::uint32_t queue : {kRx, kTx}) {
            expect_running(driver, queue);
            EXPECT_EQ(driver.memory().used(queue), 1U);
            EXPECT_EQ(driver.record().of(Observed::notify, queue).size(), 1U);
        }
        ASSERT_EQ(driver.cable().size(), 1U);
        EXPECT_EQ(driver.cable()[0].bytes, numbered_frame(60, 1));
        EXPECT_EQ(driver.counter(kDelivered), 1U);
        EXPECT_EQ(driver.counter(kSent), 1U);
        EXPECT_EQ(driver.counter(kDiscarded), 1U);
        EXPECT_EQ(driver.counter(kDiscardedToSend), 1U);
        driver.finish();
    }
};

TEST_F(W_RAC_04, EndsBehindStart) {
    RingDriver driver;
    stick(driver);
    driver.run_to(kResetBound);
    new_driver(driver);
    driver.run_to(100 * kMicrosecond);
    trigger(driver.queue_value(kRx, REG_Q_INFLIGHT) == 1 &&
                driver.queue_value(kTx, REG_Q_INFLIGHT) == 1,
            "old operations that end while the new chains are in flight");
    const std::uint32_t age = driver.queue_value(kTx, REG_Q_AGE_US);
    end_the_old_ones(driver);
    EXPECT_EQ(driver.queue_value(kTx, REG_Q_AGE_US), age);
    EXPECT_EQ(driver.record().values(Observed::dma_end, kTx), (Values{kWithoutEffect}));
    expect_only_the_new_ones(driver);
}

TEST_F(W_RAC_04, EndsBeforeStart) {
    RingDriver driver;
    stick(driver);
    driver.run_to(kResetBound);
    end_the_old_ones(driver);
    trigger(driver.record().of(Observed::dma_end, kRx).size() == 1, "old operations end first");
    new_driver(driver);
    driver.run_to(100 * kMicrosecond);
    expect_only_the_new_ones(driver);
}

TEST_F(W_RAC_04, NeighborEndsBeforeForce) {
    RingDriver driver;
    stick(driver);
    driver.run_to(10 * kMillisecond);
    trigger(driver.queue_value(kRx, REG_Q_STATE) == kAborting, "old operations end in ABORTING");
    end_the_old_ones(driver);
    driver.run_to(kResetBound);
    EXPECT_EQ(total(driver, kForce), 0U);
    EXPECT_EQ(driver.memory().read(buffer(kRx, 0), 76), received(numbered_frame(64, 0)));
    EXPECT_EQ(driver.record().times(Observed::discard, kRx), (Times{10 * kMillisecond}));
    new_driver(driver);
    driver.run_to(100 * kMicrosecond);
    expect_only_the_new_ones(driver);
}

// Race R6

/// `02 00 05 00` waits for a frame of the old settings when the reset comes.
class W_RAC_06 : public ResetRow {
  protected:
    static constexpr std::uint64_t kRequest = 50'000;  ///< t0

    static void expect_dropped(RingDriver& driver, std::uint32_t generation) {
        expect_all_released(driver);
        expect_one_reset(driver, kRequest + kResetBound);
        EXPECT_EQ(written(driver, REG_CC_DONE), Values{});
        EXPECT_EQ(driver.record().of(Observed::guest_write, kControlQueue).size(), 0U);
        EXPECT_EQ(driver.status(), 0xFFU);
        EXPECT_EQ(driver.memory().used(kControlQueue), 0U);
        EXPECT_EQ(driver.card().peek(REG_ERR_STICKY), 0U);
        EXPECT_EQ(driver.generation(), generation);
        expect_reset_values(driver);
        driver.finish(RingDriver::Chains::none);
    }
};

TEST_F(W_RAC_06, WaitsBehindCommit) {
    RingDriver driver;
    driver.latencies().set(kRx, DmaStep::data, kLongDma);
    driver.mark();
    const std::uint64_t frame = driver.receive(packet(Flow::f1));
    driver.post(add_vlan(5));
    driver.run_to(kRequest);
    trigger(driver.generation() == 1 && driver.card().peek(REG_CC_STATE) != 0,
            "a reset between COMMIT and CC_DONE");
    std::uint32_t slot = 1;
    std::uint32_t sequence = 0;
    std::uint32_t state = 0;
    after_command(driver, kControlQueue, kAbort, [&] {
        slot = driver.card().peek(REG_CC_STATE);
        sequence = driver.card().peek(REG_CC_SEQ);
        state = driver.queue_value(kControlQueue, REG_Q_STATE);
    });
    request(driver);
    driver.run_to(kMillisecond);
    EXPECT_EQ(slot, 0U);
    EXPECT_EQ(sequence, 1U);
    EXPECT_EQ(state, kHalted);
    EXPECT_EQ(driver.record().outcome(frame), kDiscard);
    EXPECT_EQ(driver.record().times(Observed::discard, kRx), (Times{kLongDma}));
    EXPECT_EQ(written(driver, REG_TBL_CTL), (Values{1, 2, 1, 3, 2}));
    expect_dropped(driver, 2);
}

TEST_F(W_RAC_06, WaitsBeforeBegin) {
    RingDriver driver;
    driver.card().hold_old_generation(true);
    driver.mark();
    driver.post(add_vlan(5));
    driver.run_to(kRequest);
    trigger(driver.card().peek(REG_CC_STATE) != 0, "a reset while the command waits for BEGIN");
    request(driver);
    driver.run_to(5 * kMillisecond);
    expect_all_released(driver);
    EXPECT_EQ(written(driver, REG_TBL_CTL), Values{});
    driver.card().hold_old_generation(false);
    driver.run_to(6 * kMillisecond);
    EXPECT_EQ(written(driver, REG_TBL_CTL), (Values{1, 3, 2}));
    expect_dropped(driver, 1);
}

/// CC_DONE comes first, and the reset right behind it.
TEST_F(W_RAC_06, DoneBeforeAbort) {
    RingDriver driver;
    driver.mark();
    driver.bench().on_before = [&](const nic::Access& access) {
        if (access.write && access.address == spec::reg(REG_CC_DONE)) {
            request(driver);
        }
    };
    driver.post(add_vlan(5));
    driver.run_to(kMillisecond);
    trigger(written(driver, REG_CC_DONE).size() == 1, "a reset at the time of CC_DONE");
    EXPECT_EQ(written(driver, REG_CC_DONE), (Values{1}));
    EXPECT_EQ(driver.card().peek(REG_ERR_STICKY), 0U);
    EXPECT_EQ(driver.status(), kOk);
    expect_all_released(driver);
    expect_one_reset(driver, kResetBound);
    expect_reset_values(driver);
    driver.finish();
}

TEST_F(W_RAC_06, NeighborCommandIsOver) {
    RingDriver driver;
    driver.mark();
    EXPECT_EQ(driver.command(add_vlan(5)), kOk);
    trigger(driver.memory().used(kControlQueue) == 1, "a reset behind the used index");
    EXPECT_EQ(driver.record().of(Observed::notify, kControlQueue).size(), 1U);
    request(driver);
    driver.run_to(kMillisecond);
    EXPECT_EQ(driver.record().count(Observed::discard), 0U);
    expect_all_released(driver);
    expect_one_reset(driver, kResetBound);
    expect_reset_values(driver);
    driver.finish();
}

// Race R10

/// One queue in every state, made by legal steps. The record is marked at the reset.
class W_RAC_10 : public ResetRow {
  protected:
    struct States {
        std::uint64_t aborting_us = 0;  ///< D2 by TIME_US.
    };
    static RingDriver::Setup without_queue_4() { return {.without_enable = 1U << 4U}; }

    static void reach(RingDriver& driver) {
        four_pairs(driver);
        driver.latencies().set(2, DmaStep::data, kStuck);
        driver.latencies().set(0, DmaStep::data, kStuck);
        driver.receive(packet(Flow::f6));
        driver.receive(packet(Flow::f1));
        driver.run_for(10 * kMicrosecond);
        driver.card().set_host_enable(2, false);
        run_until_state(driver, 2, kAborting);
        driver.run_for(10 * kMillisecond);
        driver.card().set_host_enable(0, false);
        driver.card().set_host_enable(1, false);
        driver.memory().put(3, 0, 256);
        driver.memory().set_available(3, 1);
        driver.doorbell(3);
        driver.run_for(100 * kMicrosecond);
    }
    static Values states(RingDriver& driver) {
        Values all;
        for (std::uint32_t queue = 0; queue < kQueues; ++queue) {
            all.push_back(driver.queue_value(queue, REG_Q_STATE));
        }
        return all;
    }
    static Values every_state() {
        return {kStopping, kHalted, kAborting, kError, kDisabled, kRun, kRun, kRun, kRun};
    }
    static void expect_the_rest(RingDriver& driver, std::size_t aborts) {
        EXPECT_EQ(total(driver, kAbort), aborts);
        EXPECT_EQ(total(driver, kRelease), 8U);
        EXPECT_EQ(total(driver, kStart) + total(driver, kStop) + total(driver, kResume), 0U);
        EXPECT_EQ(commands(driver, 1), (Values{kRelease}));
        EXPECT_EQ(commands(driver, 2), (Values{kForce, kRelease}));
        EXPECT_EQ(commands(driver, 4), Values{});
        for (const std::uint32_t queue : {3U, 5U, 6U, 7U, 8U}) {
            EXPECT_EQ(commands(driver, queue), (Values{kAbort, kRelease}));
        }
        EXPECT_EQ(driver.queue_value(3, REG_Q_ERR), 2U);
        EXPECT_EQ(driver.generation(), 2U);
        expect_no_trace_of_misuse(driver);
        expect_one_reset(driver, kResetBound);
        expect_reset_values(driver);
        driver.finish();
    }
};

TEST_F(W_RAC_10, EveryState) {
    RingDriver driver{without_queue_4()};
    reach(driver);
    trigger(states(driver) == every_state(), "a reset with queues in every state");
    driver.mark();
    request(driver);
    driver.run_to(kResetBound);
    EXPECT_EQ(commands(driver, 0), (Values{kAbort, kForce, kRelease}));
    EXPECT_EQ(total(driver, kForce), 2U);
    // The deadline of virtqueue 2 began about 10 ms before the reset and does not move.
    EXPECT_GT(time_of(driver, 2, kForce), 9 * kMillisecond);
    EXPECT_LT(time_of(driver, 2, kForce), 11 * kMillisecond);
    expect_at_deadline(driver, 0, kForce);
    EXPECT_EQ(commands_in(pass_of(driver, 2, kForce), 2), (Values{kForce, kRelease}));
    EXPECT_EQ(commands_in(pass_of(driver, 0, kForce), 0), (Values{kForce, kRelease}));
    EXPECT_EQ(driver.counter(kDiscarded), 2U);
    EXPECT_EQ(driver.record().count(Observed::notify), 0U);
    expect_the_rest(driver, 6);
}

TEST_F(W_RAC_10, StoppingEndsAtAbort) {
    RingDriver driver{without_queue_4()};
    reach(driver);
    trigger(states(driver) == every_state(), "a chain that ends at ABORT of its queue");
    driver.mark();
    before_command(driver, 0, kAbort, [&] { driver.finish_dma(0, 0, DmaStep::data); });
    // The element and the index are still to come, so they end at once as well.
    driver.latencies().set(0, DmaStep::element, 0);
    driver.latencies().set(0, DmaStep::index, 0);
    request(driver);
    driver.run_to(kResetBound);
    EXPECT_EQ(commands(driver, 0), (Values{refused(kAbort, 13), kRelease}));
    EXPECT_EQ(driver.memory().used(0), 1U);
    EXPECT_EQ(driver.counter(kDelivered), 1U);
    EXPECT_EQ(driver.record().of(Observed::notify, 0).size(), 0U);
    expect_the_rest(driver, 5);
}

TEST_F(W_RAC_10, StoppingEndsBeforeTheReset) {
    RingDriver driver{without_queue_4()};
    reach(driver);
    trigger(states(driver) == every_state(), "a chain that ends before the pass of the reset");
    driver.mark();
    driver.latencies().set(0, DmaStep::element, 0);
    driver.latencies().set(0, DmaStep::index, 0);
    request(driver);
    driver.finish_dma(0, 0, DmaStep::data);
    driver.run_to(kResetBound);
    EXPECT_EQ(commands(driver, 0), (Values{kRelease}));
    EXPECT_EQ(driver.memory().used(0), 1U);
    EXPECT_EQ(driver.record().of(Observed::notify, 0).size(), 0U);
    expect_the_rest(driver, 5);
}

TEST_F(W_RAC_10, NeighborNoReset) {
    RingDriver driver{without_queue_4()};
    reach(driver);
    trigger(states(driver) == every_state(), "the same states without a reset");
    driver.mark();
    driver.run_to(25 * kMillisecond);
    EXPECT_EQ(commands(driver, 0), (Values{kAbort}));
    EXPECT_EQ(commands(driver, 2), (Values{kForce}));
    EXPECT_EQ(commands(driver).size(), 2U);
    EXPECT_EQ(states(driver),
              (Values{kAborting, kHalted, kHalted, kError, kDisabled, kRun, kRun, kRun, kRun}));
    driver.finish_dma(0, 0, DmaStep::data);
    driver.run_for(kMillisecond);
    driver.finish(RingDriver::Chains::none);
}

// Race R11

/// The reset, and a command that lets virtqueue 1 run: START from DISABLED, or RESUME.
class W_RAC_11 : public ResetRow, public testing::WithParamInterface<std::uint32_t> {
  protected:
    static RingDriver::Setup stopped(bool chain) {
        const bool halted = GetParam() == kResume;
        return {.prepare =
                    [chain, halted](GuestMemory& memory) {
                        if (chain && !halted) {
                            memory.offer_transmit(kTx, 0, numbered_frame(60, 0));
                        }
                    },
                .without_enable = halted ? 0 : spec::bit(kTx)};
    }
    static void make_ready(RingDriver& driver, bool chain) {
        if (GetParam() == kResume) {
            driver.card().set_host_enable(kTx, false);
            driver.run_for(100 * kMicrosecond);
            if (chain) {
                driver.offer(kTx, numbered_frame(60, 0));
            }
        }
        driver.mark();
    }
    static std::uint32_t rest() { return GetParam() == kResume ? kHalted : kDisabled; }
    static void expect_reset_after(RingDriver& driver) {
        expect_no_trace_of_misuse(driver);
        expect_one_reset(driver, kResetBound);
        expect_reset_values(driver);
    }
};

TEST_P(W_RAC_11, ResetFirst) {
    RingDriver driver{stopped(true)};
    make_ready(driver, true);
    std::uint32_t kept = kRun;
    before_command(driver, kTx, GetParam(), [&] { request(driver); });
    after_command(driver, kTx, GetParam(), [&] { kept = driver.queue_value(kTx, REG_Q_STATE); });
    driver.card().set_host_enable(kTx, true);
    driver.run_to(kMillisecond);
    trigger(!commands(driver, kTx).empty(),
            "a reset between the read of HOST_STATE and the command");
    EXPECT_EQ(kept, rest());
    const bool halted = GetParam() == kResume;
    EXPECT_EQ(commands(driver, kTx),
              (halted ? Values{refused(kResume, 11), kRelease} : Values{refused(kStart, 11)}));
    EXPECT_EQ(total(driver, kAbort), 8U);
    EXPECT_EQ(total(driver, kRelease), halted ? 9U : 8U);
    EXPECT_EQ(driver.record().of(Observed::available_index, kTx).size(), 0U);
    EXPECT_EQ(driver.record().of(Observed::fetch, kTx).size(), 0U);
    expect_reset_after(driver);
    driver.finish(RingDriver::Chains::none);
}

TEST_P(W_RAC_11, NeighborCommandFirst) {
    RingDriver driver{stopped(true)};
    make_ready(driver, true);
    after_command(driver, kTx, GetParam(), [&] { request(driver); });
    driver.card().set_host_enable(kTx, true);
    driver.run_to(kMillisecond);
    trigger(!commands(driver, kTx).empty(), "a reset at the time of the command, behind it");
    EXPECT_EQ(driver.record().times(Observed::fetch, kTx),
              (Times{time_of(driver, kTx, GetParam())}));
    EXPECT_EQ(commands(driver, kTx), (Values{GetParam(), kAbort, kRelease}));
    expect_all_released(driver);
    EXPECT_EQ(driver.memory().used(kTx) + driver.counter(kDiscardedToSend), 1U);
    expect_reset_after(driver);
    driver.finish();
}

TEST_P(W_RAC_11, NoFetchBehindTheReset) {
    RingDriver driver{stopped(false)};
    make_ready(driver, false);
    after_command(driver, kTx, GetParam(), [&] {
        request(driver);
        driver.offer(kTx, numbered_frame(60, 0));
        driver.doorbell(kTx);
    });
    driver.card().set_host_enable(kTx, true);
    driver.run_to(kMillisecond);
    trigger(driver.memory().available(kTx) == 1, "a chain and a doorbell behind the reset");
    EXPECT_EQ(driver.record().of(Observed::available_index, kTx).size(), 1U);
    EXPECT_EQ(driver.record().of(Observed::fetch, kTx).size(), 0U);
    expect_all_released(driver);
    expect_reset_after(driver);
    driver.finish(RingDriver::Chains::none);
}

INSTANTIATE_TEST_SUITE_P(, W_RAC_11, testing::Values(kStart, kResume),
                         [](const testing::TestParamInfo<std::uint32_t>& command) {
                             return std::string{command.param == kStart ? "Start" : "Resume"};
                         });

// Race R6 with both events pending

class W_RAC_14 : public ResetRow {
  protected:
    static constexpr std::uint64_t kFull = 1'000;  ///< T

    /// Raises CTRL again after each of its clears, as long as virtqueue 8 is not aborted.
    static void keep_control(RingDriver& driver) {
        driver.bench().on_after = [&driver, on = true](const nic::Access& access) mutable {
            on = on && !writes(access, kControlQueue, kAbort);
            if (on && clears(access, EVENT_CTRL)) {
                driver.bench().raise(EVENT_CTRL);
            }
        };
    }
    /// What the first pass serves that reads HOST and CTRL as pending.
    static std::uint32_t first_with_both(const RingDriver& driver) {
        for (const PassRecord& pass : passes(driver)) {
            if ((pass.pending & 0x0AU) == 0x0A) {
                return pass.event.value_or(EVENT_FATAL);
            }
        }
        ADD_FAILURE() << "no pass with HOST and CTRL";
        return EVENT_FATAL;
    }
    static void expect_reset_only(RingDriver& driver) {
        EXPECT_EQ(written(driver, REG_TBL_CTL), (Values{1, 3, 2}));
        EXPECT_EQ(written(driver, REG_CC_DONE), Values{});
        EXPECT_EQ(driver.status(), 0xFFU);
        EXPECT_EQ(driver.generation(), 1U);
    }
    static void expect_command_and_reset(RingDriver& driver) {
        EXPECT_EQ(written(driver, REG_TBL_CTL), (Values{1, 2, 1, 3, 2}));
        EXPECT_EQ(written(driver, REG_CC_DONE), (Values{1}));
        EXPECT_EQ(driver.status(), kOk);
        EXPECT_EQ(driver.generation(), 2U);
    }
    static void expect_end(RingDriver& driver) {
        expect_all_released(driver);
        expect_one_reset(driver, kFull + kResetBound);
        EXPECT_EQ(driver.card().peek(REG_ERR_STICKY), 0U);
        expect_reset_values(driver);
        driver.finish(RingDriver::Chains::none);
    }
};

/// The slot is full and the reset requested at one time. Each fourth pass takes the events
/// in turn, so the passes in front of it decide which of the two comes first.
TEST_F(W_RAC_14, BothAtOnce) {
    std::array<int, 8> first{};
    for (int passes_before = 0; passes_before < 8; ++passes_before) {
        RingDriver driver;
        for (int i = 0; i < passes_before; ++i) {
            driver.bench().raise(EVENT_HOST);
            driver.bench().drain();
        }
        driver.mark();
        keep_control(driver);
        driver.post(add_vlan(5));
        driver.run_to(kFull);
        request(driver);
        driver.run_to(kMillisecond);
        const std::uint32_t event = first_with_both(driver);
        ++first.at(event);
        if (event == EVENT_HOST) {
            expect_reset_only(driver);
        } else {
            expect_command_and_reset(driver);
        }
        expect_end(driver);
    }
    trigger(first.at(EVENT_HOST) > 0 && first.at(EVENT_CTRL) > 0, "each of the two came first");
}

TEST_F(W_RAC_14, ResetBeforeTheClear) {
    RingDriver driver;
    driver.mark();
    keep_control(driver);
    driver.bench().on_before = [&driver, done = false](const nic::Access& access) mutable {
        if (!done && clears(access, EVENT_CTRL)) {
            done = true;
            request(driver);
        }
    };
    driver.post(add_vlan(5));
    driver.run_to(kMillisecond);
    trigger(written(driver, REG_RESET_DONE).size() == 1, "a reset in front of the clear of CTRL");
    expect_command_and_reset(driver);
    expect_end(driver);
}

TEST_F(W_RAC_14, NeighborCommandIsOver) {
    RingDriver driver;
    driver.mark();
    EXPECT_EQ(driver.command(add_vlan(5)), kOk);
    EXPECT_EQ(driver.card().active_word(SET_VLAN), 0x20U);
    request(driver);
    driver.run_to(kMillisecond);
    trigger(written(driver, REG_RESET_DONE).size() == 1, "a reset behind the used index");
    EXPECT_EQ(driver.memory().used(kControlQueue), 1U);
    expect_command_and_reset(driver);
    expect_end(driver);
}

// ABORT while the status byte is written

class W_RAC_21 : public ResetRow {
  protected:
    /// Runs until CC_DONE, 100 ms at most, and returns K.
    static std::uint64_t run_to_answer(RingDriver& driver) {
        for (int step = 0; step < 1'000 && write_times(driver, REG_CC_DONE).empty(); ++step) {
            driver.run_for(kMicrosecond);
        }
        const Times done = write_times(driver, REG_CC_DONE);
        if (done.empty()) {
            ADD_FAILURE() << "no CC_DONE within 1 ms";
            return 0;
        }
        return done.front();
    }
};

TEST_F(W_RAC_21, Reset) {
    RingDriver driver;
    driver.latencies().set(kControlQueue, DmaStep::status, kLongDma);
    driver.mark();
    driver.post(add_vlan(5));
    const std::uint64_t done = run_to_answer(driver);
    driver.run_to(done + 50'000);
    request(driver);
    driver.run_to(done + 199'999);
    trigger(driver.queue_value(kControlQueue, REG_Q_STATE) == kAborting,
            "ABORT while the status byte is on its way");
    EXPECT_EQ(driver.status(), 0xFFU);
    driver.run_to(done + kMillisecond);
    EXPECT_EQ(driver.status(), kOk);
    EXPECT_EQ(driver.record().times(Observed::guest_write, kControlQueue),
              (Times{done + kLongDma}));
    EXPECT_EQ(driver.record().times(Observed::discard, kControlQueue), (Times{done + kLongDma}));
    EXPECT_EQ(driver.record().of(Observed::used_element, kControlQueue).size(), 0U);
    EXPECT_EQ(driver.memory().used(kControlQueue), 0U);
    EXPECT_EQ(driver.record().of(Observed::fetch, kControlQueue).size(), 1U);
    EXPECT_EQ(driver.record().count(Observed::notify), 0U);
    expect_all_released(driver);
    expect_one_reset(driver, done + kLongDma + (100 * kMicrosecond));
    expect_reset_values(driver);
    driver.finish(RingDriver::Chains::none);
}

TEST_F(W_RAC_21, Recovery) {
    RingDriver driver;
    driver.latencies().set(kControlQueue, 0, DmaStep::status, kStuck);
    driver.mark();
    driver.post(add_vlan(5));
    const std::uint64_t done = run_to_answer(driver);
    run_until_state(driver, kControlQueue, kAborting);
    driver.run_for(5 * kMillisecond);
    trigger(driver.queue_value(kControlQueue, REG_Q_STATE) == kAborting,
            "a status byte that arrives in ABORTING");
    EXPECT_GE(time_of(driver, kControlQueue, kStop), done + (20 * kMillisecond));
    EXPECT_LT(time_of(driver, kControlQueue, kStop), done + (31 * kMillisecond));
    expect_at_deadline(driver, kControlQueue, kAbort);
    driver.finish_dma(kControlQueue, 0, DmaStep::status);
    EXPECT_EQ(driver.status(), kOk);
    EXPECT_EQ(driver.queue_value(kControlQueue, REG_Q_STATE), kHalted);
    EXPECT_EQ(driver.memory().used(kControlQueue), 0U);
    driver.run_for(kMillisecond);
    EXPECT_EQ(commands(driver, kControlQueue), (Values{kStop, kAbort, kResume}));
    const std::uint64_t resume_ns = time_of(driver, kControlQueue, kResume);
    EXPECT_EQ(driver.record().values(Observed::fetch, kControlQueue), (Values{0, 0}));
    EXPECT_EQ(last(driver.record().times(Observed::fetch, kControlQueue)), resume_ns);
    EXPECT_EQ(written(driver, REG_CC_DONE), (Values{1, 2}));
    EXPECT_EQ(driver.generation(), 2U);
    EXPECT_EQ(driver.record().of(Observed::used_element, kControlQueue).size(), 1U);
    EXPECT_EQ(driver.memory().used(kControlQueue), 1U);
    EXPECT_EQ(driver.record().of(Observed::notify, kControlQueue).size(), 1U);
    EXPECT_EQ(driver.card().active_word(SET_VLAN), 0x20U);
    driver.finish();
}

TEST_F(W_RAC_21, NeighborAbortBehindTheIndex) {
    RingDriver driver;
    driver.mark();
    EXPECT_EQ(driver.command(add_vlan(5)), kOk);
    trigger(driver.memory().used(kControlQueue) == 1, "ABORT behind the used index");
    request(driver);
    driver.run_to(kMillisecond);
    EXPECT_EQ(driver.record().count(Observed::discard), 0U);
    EXPECT_EQ(driver.record().of(Observed::fetch, kControlQueue).size(), 1U);
    driver.finish();
}

/// The control queue is aborted with a command in its slot, and the host switches it off
/// and on again before RESUME.
class W_RAC_21_Again : public ResetRow {};

TEST_F(W_RAC_21_Again, HostSwitchesOffAndOn) {
    RingDriver driver;
    driver.card().hold_old_generation(true);
    driver.mark();
    driver.post(add_vlan(5));
    driver.run_to(100 * kMicrosecond);
    driver.card().set_host_enable(kControlQueue, false);
    run_until_state(driver, kControlQueue, kHalted);
    driver.run_for(kMillisecond);
    trigger(driver.record().of(Observed::discard, kControlQueue).size() == 1,
            "a command that ABORT takes out of the slot");
    EXPECT_EQ(driver.card().peek(REG_CC_STATE), 0U);
    EXPECT_EQ(driver.card().next_fetch(kControlQueue), 0U);
    driver.card().set_host_enable(kControlQueue, true);
    driver.card().set_host_enable(kControlQueue, false);
    driver.card().set_host_enable(kControlQueue, true);
    driver.run_for(100 * kMicrosecond);
    driver.card().hold_old_generation(false);
    driver.run_for(kMillisecond);
    EXPECT_EQ(commands(driver, kControlQueue), (Values{kStop, kAbort, kResume}));
    EXPECT_EQ(driver.record().values(Observed::fetch, kControlQueue), (Values{0, 0}));
    EXPECT_EQ(driver.record().of(Observed::guest_write, kControlQueue).size(), 3U);
    EXPECT_EQ(driver.record().of(Observed::used_element, kControlQueue).size(), 1U);
    EXPECT_EQ(driver.status(), kOk);
    EXPECT_EQ(written(driver, REG_CC_DONE), (Values{2}));
    EXPECT_EQ(driver.generation(), 1U);
    driver.finish();
}

// The reset itself

class W_RST_01 : public ResetRow {
  protected:
    static void change_everything(RingDriver& driver) {
        for (const Bytes& command : {set_promiscuous(1), set_all_multicast(1), mac_table(2, 3),
                                     add_vlan(5), add_vlan(4'094), set_address(kA), rss_config(),
                                     coalesce_tx(8, 100), coalesce_rx(8, 100)}) {
            EXPECT_EQ(driver.command(command), kOk);
        }
        driver.card().set_link(true, 1'000'000);
        driver.run_for(100 * kMicrosecond);
    }
};

TEST_F(W_RST_01, EveryField) {
    RingDriver driver;
    for (std::uint8_t i = 0; i < 10; ++i) {
        driver.receive(numbered_frame(60, i));
        driver.run_for(10 * kMicrosecond);
    }
    change_everything(driver);
    trigger(driver.card().active_word(SET_RX_MODE) == 3 && driver.generation() == 9,
            "a bank without a reset value");
    driver.mark();
    request(driver);
    driver.run_to(kMillisecond);
    expect_one_reset(driver, kMillisecond);
    expect_reset_values(driver, kA);
    EXPECT_EQ(driver.card().peek(REG_LINK_RATE), 1'000'000U);
    EXPECT_EQ(driver.counter(kReceived), 10U);
    EXPECT_EQ(driver.counter(kDelivered), 10U);
    EXPECT_EQ(driver.counter(kFetched), 0U);
    EXPECT_EQ(driver.generation(), 10U);
    // The same once more changes nothing.
    driver.mark();
    request(driver);
    driver.run_to(kMillisecond);
    EXPECT_EQ(commands(driver).size(), 0U);
    expect_one_reset(driver, kMillisecond);
    expect_reset_values(driver, kA);
    EXPECT_EQ(driver.counter(kReceived), 10U);
    driver.finish();
}

TEST_F(W_RST_01, NeighborNothingChanged) {
    RingDriver driver;
    driver.mark();
    request(driver);
    driver.run_to(kMillisecond);
    trigger(written(driver, REG_RESET_DONE).size() == 1, "a reset of the first bank");
    expect_one_reset(driver, kMillisecond);
    expect_reset_values(driver);
    driver.finish(RingDriver::Chains::none);
}

/// A frame of the present settings whose classification takes 200,000.
class W_RST_02 : public ResetRow {
  protected:
    static std::uint64_t arrive(RingDriver& driver) {
        return driver.card().receive(numbered_frame(60, 0), driver.card().now_ns(), kLongDma);
    }
    static std::uint64_t time_of_second_begin(const RingDriver& driver) {
        const Times table = write_times(driver, REG_TBL_CTL);
        return table.size() > 2 ? table[2] : 0;
    }
};

TEST_F(W_RST_02, HeldBeforeBegin) {
    RingDriver driver;
    driver.mark();
    const std::uint64_t frame = arrive(driver);
    driver.post(add_vlan(5));
    driver.run_to(50 * kMicrosecond);
    trigger(driver.card().peek(REG_TBL_OLDEST) != driver.generation(),
            "a frame of the old settings when every queue is off");
    request(driver);
    driver.run_to(kLongDma - 1);
    EXPECT_EQ(total(driver, kRelease), std::size_t{kQueues});
    EXPECT_EQ(written(driver, REG_TBL_CTL), (Values{1, 2}));
    driver.run_to(kMillisecond);
    EXPECT_EQ(written(driver, REG_TBL_CTL), (Values{1, 2, 1, 3, 2}));
    EXPECT_GE(time_of_second_begin(driver), kLongDma);
    expect_one_reset(driver, kLongDma + (100 * kMicrosecond));
    EXPECT_EQ(driver.record().outcome(frame), kNoQueue);
    expect_reset_values(driver);
    driver.finish(RingDriver::Chains::none);
}

TEST_F(W_RST_02, HeldBehindCommit) {
    RingDriver driver;
    driver.mark();
    const std::uint64_t frame = arrive(driver);
    request(driver);
    driver.run_to(kLongDma - 1);
    trigger(driver.generation() == 1 && driver.card().peek(REG_TBL_OLDEST) == 0,
            "a frame that holds the settings from before the defaults");
    EXPECT_EQ(written(driver, REG_TBL_CTL), (Values{1, 3, 2}));
    EXPECT_EQ(written(driver, REG_RESET_DONE), Values{});
    driver.run_to(kMillisecond);
    EXPECT_GE(expect_one_reset(driver, kLongDma + (100 * kMicrosecond)), kLongDma);
    EXPECT_EQ(written(driver, REG_TBL_CTL), (Values{1, 3, 2}));
    EXPECT_EQ(driver.record().outcome(frame), kNoQueue);
    expect_reset_values(driver);
    driver.finish(RingDriver::Chains::none);
}

TEST_F(W_RST_02, NeighborNoFrame) {
    RingDriver driver;
    driver.mark();
    request(driver);
    driver.run_to(kMillisecond);
    trigger(written(driver, REG_RESET_DONE).size() == 1, "a reset without a frame");
    expect_one_reset(driver, 100 * kMicrosecond);
    driver.finish(RingDriver::Chains::none);
}

class W_RST_06 : public ResetRow {
  protected:
    static void expect_forced(RingDriver& driver, std::size_t forces) {
        EXPECT_EQ(total(driver, kForce), forces);
        for (const Command& each : commands(driver)) {
            if (each.command == kForce) {
                EXPECT_EQ(commands_in(pass_of(driver, each.queue, kForce), each.queue),
                          (Values{kForce, kRelease}));
            }
        }
        expect_all_released(driver);
        expect_one_reset(driver, kResetBound);
        expect_reset_values(driver);
    }
};

TEST_F(W_RST_06, EveryQueueStuck) {
    RingDriver driver;
    stick_everywhere(driver);
    trigger(in_flight(driver) == 9, "a stuck chain in each queue");
    driver.mark();
    request(driver);
    driver.run_to(kResetBound);
    expect_forced(driver, 9);
    EXPECT_EQ(driver.counter(kDiscarded), 4U);
    EXPECT_EQ(driver.counter(kDiscardedToSend), 4U);
    driver.finish();
}

/// The host changes the enable of another queue every 5 ms, which moves no deadline.
TEST_F(W_RST_06, EnableChangesOfAnotherQueue) {
    RingDriver driver;
    driver.latencies().set(kTx, DmaStep::data, kStuck);
    driver.offer(kTx, numbered_frame(60, 0));
    driver.doorbell(kTx);
    driver.run_for(10 * kMicrosecond);
    trigger(in_flight(driver) == 1, "a stuck chain, and changes of another queue");
    driver.mark();
    request(driver);
    for (std::uint32_t i = 1; i < 8; ++i) {
        driver.run_to(5 * kMillisecond * i);
        driver.card().set_host_enable(3, i % 2 == 0);
    }
    driver.run_to(kResetBound);
    expect_at_deadline(driver, kTx, kForce);
    expect_forced(driver, 1);
    driver.finish(RingDriver::Chains::none);
}

TEST_F(W_RST_06, NeighborOneQueueStuck) {
    RingDriver driver;
    driver.latencies().set(kTx, DmaStep::data, kStuck);
    driver.offer(kTx, numbered_frame(60, 0));
    driver.doorbell(kTx);
    driver.run_for(10 * kMicrosecond);
    trigger(in_flight(driver) == 1, "a stuck chain in one queue");
    driver.mark();
    request(driver);
    driver.run_to(kResetBound);
    expect_forced(driver, 1);
    driver.finish(RingDriver::Chains::none);
}

class W_RST_08 : public ResetRow {
  protected:
    /// The six bytes that the host reads from the configuration space.
    static Address address_in_config(RingDriver& driver) {
        driver.mark();
        driver.card().read_config();
        Address address{};
        const Values low = driver.record().values(Observed::config_read, 0);
        const Values high = driver.record().values(Observed::config_read, 4);
        if (low.empty() || high.empty()) {
            ADD_FAILURE() << "no read of the configuration space";
            return address;
        }
        for (std::size_t i = 0; i < address.size(); ++i) {
            address.at(i) = static_cast<std::uint8_t>((i < 4 ? low[0] : high[0]) >> (8 * (i % 4)));
        }
        return address;
    }
};

TEST_F(W_RST_08, DriverReload) {
    RingDriver driver;
    EXPECT_EQ(driver.command(set_address(kA)), kOk);
    EXPECT_EQ(address_in_config(driver), kA);
    request(driver);
    driver.run_for(kMillisecond);
    trigger(written(driver, REG_RESET_DONE).size() == 1, "a reset behind MAC_ADDR_SET");
    driver.connect_again({});
    driver.run_for(100 * kMicrosecond);
    const std::uint64_t to_a = driver.receive(to(kA, packet(Flow::f1)));
    driver.run_for(10 * kMicrosecond);
    const std::uint64_t to_factory = driver.receive(packet(Flow::f1));
    driver.run_for(100 * kMicrosecond);
    EXPECT_EQ(driver.record().outcome(to_a), 0U);
    EXPECT_NE(driver.record().outcome(to_factory), 0U);
    EXPECT_EQ(driver.memory().read(buffer(0, 0), 72), received(to(kA, packet(Flow::f1))));
    EXPECT_EQ(driver.memory().used(0), 1U);
    EXPECT_EQ(address_in_config(driver), kA);
    driver.finish();
}

TEST_F(W_RST_08, NeighborPowerLoss) {
    RingDriver driver;
    EXPECT_EQ(address_in_config(driver), kFactory);
    trigger(driver.record().count(Observed::config_read) == 6, "a read behind power-on");
    driver.finish(RingDriver::Chains::none);
}

class W_RST_09 : public ResetRow {
  protected:
    void expect_command_completes(const Bytes& command, const Address& address) {
        RingDriver driver;
        driver.mark();
        bool requested = false;
        driver.bench().on_after = [&](const nic::Access& access) {
            if (!requested && access.write && access.address == spec::reg(REG_TBL_CTL) &&
                access.value == 2) {
                requested = true;
                request(driver);
            }
        };
        driver.post(command);
        driver.run_to(kMillisecond);
        trigger(requested, "a reset between COMMIT and CC_DONE");
        EXPECT_EQ(written(driver, REG_CC_DONE), (Values{1}));
        EXPECT_LT(first(write_times(driver, REG_CC_DONE)), time_of(driver, kControlQueue, kAbort));
        EXPECT_EQ(driver.card().peek(REG_ERR_STICKY), 0U);
        EXPECT_EQ(driver.status(), kOk);
        const std::uint64_t done = expect_one_reset(driver, kResetBound);
        for (const std::uint64_t time_ns :
             driver.record().times(Observed::guest_write, kControlQueue)) {
            EXPECT_LT(time_ns, done);
        }
        expect_reset_values(driver, address);
        driver.finish();
    }
};

TEST_F(W_RST_09, Vlan) { expect_command_completes(add_vlan(5), kFactory); }
TEST_F(W_RST_09, MacAddress) { expect_command_completes(set_address(kA), kA); }

TEST_F(W_RST_09, NeighborAbortBeforeCommit) {
    RingDriver driver;
    driver.card().hold_old_generation(true);
    driver.mark();
    driver.post(set_address(kA));
    driver.run_to(100 * kMicrosecond);
    trigger(driver.card().peek(REG_CC_STATE) != 0, "a reset before COMMIT");
    request(driver);
    driver.run_to(200 * kMicrosecond);
    driver.card().hold_old_generation(false);
    driver.run_to(kMillisecond);
    EXPECT_EQ(written(driver, REG_CC_DONE), Values{});
    EXPECT_EQ(driver.status(), 0xFFU);
    expect_one_reset(driver, kResetBound);
    expect_reset_values(driver, kFactory);
    driver.finish(RingDriver::Chains::none);
}

class W_RST_11 : public ResetRow {};

/// The longest reset of docs/spec/firmware.md, Deadlines in numbers: 33.8 ms.
TEST_F(W_RST_11, EverythingAtOnce) {
    RingDriver driver;
    stick_everywhere(driver);
    trigger(in_flight(driver) == 9, "a stuck chain in each queue, and every event again");
    std::uint64_t arrived = 0;
    driver.bench().on_before = [&](const nic::Access& access) {
        if (arrived == 0 && access.write && access.address == spec::reg(REG_TBL_CTL) &&
            access.value == 3) {
            arrived = driver.card().now_ns();
            driver.card().receive(numbered_frame(60, 0), arrived, kLongDma);
        }
    };
    driver.bench().keep_pending({EVENT_FATAL, EVENT_HOST, EVENT_QUEUE, EVENT_CTRL, EVENT_TABLE,
                                 EVENT_MBOX, EVENT_LINK, EVENT_TIMER});
    driver.mark();
    request(driver);
    driver.run_to(kResetBound);
    driver.bench().on_after = nullptr;
    EXPECT_GT(arrived, driver.marked_ns());
    const std::uint64_t done = expect_one_reset(driver, kResetBound);
    EXPECT_GE(done, arrived + kLongDma - driver.marked_ns());
    EXPECT_EQ(total(driver, kForce), 9U);
    expect_all_released(driver);
    expect_reset_values(driver);
    driver.finish();
}

/// W-RST-06: the frame comes, and no event is raised again.
TEST_F(W_RST_11, NeighborNoOtherEvent) {
    RingDriver driver;
    stick_everywhere(driver);
    trigger(in_flight(driver) == 9, "a stuck chain in each queue");
    driver.mark();
    request(driver);
    driver.run_to(kResetBound);
    expect_one_reset(driver, kResetBound);
    EXPECT_EQ(total(driver, kForce), 9U);
    expect_all_released(driver);
    driver.finish();
}

}  // namespace
}  // namespace directed
