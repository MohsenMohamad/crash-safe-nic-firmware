#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include "bench.hpp"
#include "driver.hpp"
#include "host/checks/check.hpp"
#include "host/checks/spec.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"
#include "life_row.hpp"
#include "ring_driver.hpp"
#include "ring_row.hpp"
#include "rings.hpp"
#include "traffic.hpp"

// Chains that ABORT or FORCE discards without a reset, and what the queue does with them
// when it runs again: W-QUE-03, W-QUE-04, W-QUE-07, W-QUE-12, W-QUE-13, W-QUE-21, W-RAC-13
// with ABORT and FORCE, W-RAC-19 with ABORT. And a link change during a reset: W-RST-07.
namespace directed {
namespace {

namespace spec = nic::checks::spec;
using nic::DmaStep;
using nic::Observed;

constexpr std::uint32_t kRx = 0;
constexpr std::uint32_t kTx = 1;
constexpr std::uint32_t kControlQueue = 8;
constexpr std::uint64_t kLongDma = 200'000;

class RecoveryRow : public LifeRow {
  protected:
    /// A frame of 60 bytes in virtqueue 1 with this step stuck. The host switches the queue
    /// off, unless the firmware shall find the chain by its age.
    static void stick(RingDriver& driver, DmaStep step, std::uint64_t latency_ns = kStuck) {
        driver.latencies().set(kTx, 0, step, latency_ns);
        driver.offer(kTx, numbered_frame(60, 0));
        driver.mark();
        driver.doorbell(kTx);
        driver.run_for(10 * kMicrosecond);
    }
    static void switch_off(RingDriver& driver) { driver.card().set_host_enable(kTx, false); }

    static void expect_discarded(RingDriver& driver) {
        EXPECT_EQ(driver.counter(kDiscardedToSend), 1U);
        EXPECT_EQ(driver.counter(kSent), 0U);
        EXPECT_EQ(driver.queue_value(kTx, REG_Q_BYTES), 0U);
        EXPECT_EQ(driver.record().of(Observed::discard, kTx).size(), 1U);
        EXPECT_EQ(driver.memory().used(kTx), 0U);
        EXPECT_EQ(driver.record().of(Observed::notify, kTx).size(), 0U);
        EXPECT_EQ(driver.card().next_fetch(kTx), 0U);
    }
    /// The heads that virtqueue 1 fetches at RESUME, where the discarded ones come first.
    static void expect_fetched_at_resume(RingDriver& driver, const Values& heads) {
        const std::uint64_t resume_ns = time_of(driver, kTx, kResume);
        Values seen;
        for (const nic::Observation& entry : driver.record().of(Observed::fetch, kTx)) {
            if (entry.time_ns - driver.marked_ns() == resume_ns) {
                seen.push_back(entry.value);
            }
        }
        EXPECT_EQ(seen, heads);
        EXPECT_EQ(driver.counter(kSent), heads.size());
        EXPECT_EQ(driver.memory().used(kTx), heads.size());
    }
};

class W_QUE_03 : public RecoveryRow {};

TEST_F(W_QUE_03, EndsBehindAbort) {
    RingDriver driver;
    stick(driver, DmaStep::index);
    switch_off(driver);
    driver.run_to(kMillisecond);
    driver.run_to(first_read_ns(driver, kTx, kStopping) + kDeadline + (101 * kMicrosecond));
    trigger(driver.queue_value(kTx, REG_Q_STATE) == kAborting, "a used index 20,101 us late");
    driver.finish_dma(kTx, 0, DmaStep::index);
    EXPECT_EQ(driver.queue_value(kTx, REG_Q_STATE), kHalted);
    driver.run_for(5 * kMillisecond);
    EXPECT_EQ(commands(driver, kTx), (Values{kStop, kAbort}));
    expect_at_deadline(driver, kTx, kAbort);
    expect_discarded(driver);
    driver.finish(RingDriver::Chains::none);
}

/// W-QUE-02 with the same host.
TEST_F(W_QUE_03, NeighborEndsBeforeTheDeadline) {
    RingDriver driver;
    stick(driver, DmaStep::index);
    switch_off(driver);
    driver.run_to(kMillisecond);
    driver.run_to(first_read_ns(driver, kTx, kStopping) + kDeadline - (101 * kMicrosecond));
    trigger(driver.queue_value(kTx, REG_Q_STATE) == kStopping, "a used index 19,899 us late");
    driver.finish_dma(kTx, 0, DmaStep::index);
    driver.run_for(5 * kMillisecond);
    EXPECT_EQ(commands(driver, kTx), (Values{kStop}));
    EXPECT_EQ(driver.queue_value(kTx, REG_Q_STATE), kHalted);
    EXPECT_EQ(driver.counter(kSent), 1U);
    EXPECT_EQ(driver.counter(kDiscardedToSend), 0U);
    EXPECT_EQ(driver.memory().used(kTx), 1U);
    EXPECT_EQ(driver.card().next_fetch(kTx), 1U);
    driver.finish();
}

class W_QUE_04 : public RecoveryRow {
  protected:
    static void release_after(RingDriver& driver, std::uint64_t after_ns) {
        stick(driver, DmaStep::index);
        switch_off(driver);
        run_until_state(driver, kTx, kAborting);
        driver.run_for(kMillisecond);
        driver.run_to(first_read_ns(driver, kTx, kAborting) + after_ns);
    }
};

TEST_F(W_QUE_04, EndsBeforeTheDeadline) {
    RingDriver driver;
    release_after(driver, kDeadline - (101 * kMicrosecond));
    trigger(driver.queue_value(kTx, REG_Q_STATE) == kAborting, "an end 19,899 us after ABORTING");
    driver.finish_dma(kTx, 0, DmaStep::index);
    EXPECT_EQ(driver.queue_value(kTx, REG_Q_STATE), kHalted);
    driver.run_for(5 * kMillisecond);
    EXPECT_EQ(commands(driver, kTx), (Values{kStop, kAbort}));
    expect_discarded(driver);
    driver.finish(RingDriver::Chains::none);
}

TEST_F(W_QUE_04, NeighborEndsBehindForce) {
    RingDriver driver;
    release_after(driver, kDeadline + (101 * kMicrosecond));
    trigger(driver.queue_value(kTx, REG_Q_STATE) == kHalted, "an end 20,101 us after ABORTING");
    EXPECT_EQ(commands(driver, kTx), (Values{kStop, kAbort, kForce}));
    expect_at_deadline(driver, kTx, kForce);
    expect_discarded(driver);
    const Bytes ring = driver.memory().read(used_ring(kTx), 6 + (8 * 256));
    driver.finish_dma(kTx, 0, DmaStep::index);
    driver.run_for(kMillisecond);
    EXPECT_EQ(driver.memory().read(used_ring(kTx), ring.size()), ring);
    EXPECT_EQ(last(driver.record().values(Observed::dma_end, kTx)),
              static_cast<std::uint32_t>(DmaStep::index) + nic::NO_EFFECT);
    expect_discarded(driver);
    driver.finish(RingDriver::Chains::none);
}

class W_QUE_07 : public RecoveryRow {};

/// W-QUE-06 with a stuck chain.
TEST_F(W_QUE_07, EnabledAgainWhileStopping) {
    RingDriver driver;
    stick(driver, DmaStep::data);
    switch_off(driver);
    driver.run_for(100 * kMicrosecond);
    trigger(driver.queue_value(kTx, REG_Q_STATE) == kStopping,
            "an enable during STOPPING with a stuck chain");
    driver.card().set_host_enable(kTx, true);
    driver.offer(kTx, numbered_frame(60, 1));
    driver.doorbell(kTx);
    driver.run_to(60 * kMillisecond);
    EXPECT_EQ(commands(driver, kTx), (Values{kStop, kAbort, kForce, kResume}));
    expect_at_deadline(driver, kTx, kAbort);
    expect_at_deadline(driver, kTx, kForce);
    EXPECT_EQ(commands_in(pass_of(driver, kTx, kForce), kTx), (Values{kForce, kResume}));
    expect_fetched_at_resume(driver, {0, 1});
    expect_running(driver, kTx);
    driver.finish();
}

/// W-QUE-06 with the same host.
TEST_F(W_QUE_07, NeighborNothingStuck) {
    RingDriver driver;
    stick(driver, DmaStep::data, kLongest);
    switch_off(driver);
    driver.run_for(100 * kMicrosecond);
    trigger(driver.queue_value(kTx, REG_Q_STATE) == kStopping, "an enable during STOPPING");
    driver.card().set_host_enable(kTx, true);
    driver.offer(kTx, numbered_frame(60, 1));
    driver.doorbell(kTx);
    driver.run_to(60 * kMillisecond);
    EXPECT_EQ(commands(driver, kTx), (Values{kStop, kResume}));
    EXPECT_EQ(driver.record().values(Observed::fetch, kTx), (Values{0, 1}));
    EXPECT_EQ(driver.counter(kSent), 2U);
    EXPECT_EQ(driver.counter(kDiscardedToSend), 0U);
    expect_running(driver, kTx);
    driver.finish();
}

/// Three chains from next index 4 on. The first frame has left, and its element sticks.
TEST_F(W_QUE_07, FramesLeaveTwice) {
    RingDriver::Setup setup;
    setup.bases = {{kTx, 4}};
    RingDriver driver{setup};
    driver.latencies().set(kTx, 0, DmaStep::element, kStuck);
    for (std::uint8_t number = 0; number < 3; ++number) {
        driver.offer(kTx, numbered_frame(60, number));
    }
    driver.mark();
    driver.doorbell(kTx);
    std::uint32_t next = 0;
    after_command(driver, kTx, kForce, [&] { next = driver.card().next_fetch(kTx); });
    driver.run_to(80 * kMillisecond);
    trigger(driver.record().of(Observed::discard, kTx).size() == 3, "three chains to fetch again");
    EXPECT_EQ(commands(driver, kTx), (Values{kStop, kAbort, kForce, kResume}));
    EXPECT_EQ(next, 4U);
    const Values heads = driver.record().values(Observed::fetch, kTx);
    ASSERT_EQ(heads.size(), 6U);
    EXPECT_TRUE(std::ranges::equal(std::span{heads}.first(3), std::span{heads}.last(3)));
    EXPECT_EQ(driver.counter(kFetched), 6U);
    EXPECT_EQ(driver.counter(kDiscardedToSend), 3U);
    EXPECT_EQ(driver.counter(kSent), 3U);
    EXPECT_EQ(driver.cable().size(), 6U);
    driver.finish(RingDriver::Chains::none);
}

/// Virtqueue 0 sticks at 0, `02 00 05 00` arrives at 1 ms, and virtqueue 2 sticks at 50 ms.
class W_QUE_12 : public RecoveryRow {
  protected:
    static void run_with(RingDriver& driver, std::uint64_t data_ns) {
        EXPECT_EQ(driver.command(set_pairs(4)), kOk);
        driver.latencies().set(kRx, 0, DmaStep::data, data_ns);
        driver.latencies().set(2, 0, DmaStep::data, data_ns);
        driver.mark();
        driver.receive(packet(Flow::f1));
        driver.run_to(kMillisecond);
        driver.post(add_vlan(5));
        driver.run_to(50 * kMillisecond);
        EXPECT_EQ(driver.queue_value(kControlQueue, REG_Q_AGE_US), 0U);
        driver.receive(packet(Flow::f6));
        driver.run_to(130 * kMillisecond);
        EXPECT_EQ(driver.generation(), 2U);
        EXPECT_EQ(written(driver, REG_CC_DONE).size(), 1U);
        EXPECT_EQ(driver.status(), kOk);
        EXPECT_EQ(commands(driver, kControlQueue), Values{});
    }
};

TEST_F(W_QUE_12, TwoStuckQueues) {
    RingDriver driver;
    run_with(driver, kStuck);
    trigger(driver.record().of(Observed::fetch, 2).size() == 1, "two stuck frames, one command");
    const std::uint64_t done = first(write_times(driver, REG_CC_DONE));
    EXPECT_GT(done, time_of(driver, kRx, kForce));
    EXPECT_LT(done, 121 * kMillisecond);
    EXPECT_EQ(commands(driver, kRx), (Values{kStop, kAbort, kForce, kResume}));
    EXPECT_EQ(commands(driver, 2), (Values{kStop, kAbort, kForce, kResume}));
    EXPECT_EQ(driver.card().next_fetch(kRx), 0U);
    driver.finish();
}

TEST_F(W_QUE_12, NeighborLongestLatency) {
    RingDriver driver;
    run_with(driver, kLongest);
    trigger(driver.record().of(Observed::fetch, 2).size() == 1, "two frames of 200 us");
    EXPECT_LT(first(write_times(driver, REG_CC_DONE)), 11 * kMillisecond);
    EXPECT_EQ(commands(driver).size(), 0U);
    driver.finish();
}

class W_QUE_13 : public RecoveryRow {
  protected:
    /// The host switches the queue off, waits for HALTED, and switches it on again.
    static void off_and_on(RingDriver& driver, std::uint32_t queue) {
        driver.card().set_host_enable(queue, false);
        run_until_state(driver, queue, kHalted);
        driver.run_for(100 * kMicrosecond);
        driver.card().set_host_enable(queue, true);
        driver.run_for(100 * kMicrosecond);
    }
};

TEST_F(W_QUE_13, CommandInTheSlot) {
    RingDriver driver;
    driver.card().hold_old_generation(true);
    driver.mark();
    driver.post(add_vlan(5));
    driver.run_to(100 * kMicrosecond);
    trigger(driver.card().peek(REG_CC_STATE) != 0, "ABORT with a command in the slot");
    std::uint32_t slot = 1;
    after_command(driver, kControlQueue, kAbort, [&] { slot = driver.card().peek(REG_CC_STATE); });
    off_and_on(driver, kControlQueue);
    EXPECT_EQ(slot, 0U);
    driver.card().hold_old_generation(false);
    driver.run_for(kMillisecond);
    EXPECT_EQ(commands(driver, kControlQueue), (Values{kStop, kAbort, kResume}));
    EXPECT_EQ(driver.record().values(Observed::fetch, kControlQueue), (Values{0, 0}));
    EXPECT_EQ(written(driver, REG_CC_DONE), (Values{2}));
    EXPECT_EQ(driver.status(), kOk);
    EXPECT_EQ(driver.record().of(Observed::used_element, kControlQueue).size(), 1U);
    driver.finish();
}

TEST_F(W_QUE_13, NeighborReceivedFrame) {
    RingDriver driver;
    driver.latencies().set(kRx, 0, DmaStep::data, kStuck);
    driver.mark();
    driver.receive(numbered_frame(64, 0));
    driver.run_to(100 * kMicrosecond);
    trigger(driver.queue_value(kRx, REG_Q_INFLIGHT) == 1, "ABORT with a frame in flight");
    off_and_on(driver, kRx);
    EXPECT_EQ(commands(driver, kRx), (Values{kStop, kAbort, kForce, kResume}));
    EXPECT_EQ(driver.counter(kDiscarded), 1U);
    EXPECT_EQ(driver.memory().used(kRx), 0U);
    driver.receive(numbered_frame(64, 1));
    driver.run_for(100 * kMicrosecond);
    // The next frame takes the buffer of the discarded one.
    EXPECT_EQ(driver.memory().element(kRx, 0), (Element{.head = 0, .length = 76}));
    EXPECT_EQ(driver.memory().used(kRx), 1U);
    driver.finish();
}

class W_QUE_21 : public RecoveryRow {
  protected:
    static PassRecord pass_with_force(RingDriver& driver, bool enabled) {
        driver.latencies().set(kRx, 0, DmaStep::data, kStuck);
        driver.mark();
        driver.receive(numbered_frame(64, 0));
        driver.run_to(100 * kMicrosecond);
        driver.card().set_host_enable(kRx, enabled);
        run_until_state(driver, kRx, enabled ? kAborting : kHalted);
        if (enabled) {
            run_until_state(driver, kRx, kRun);
        }
        driver.run_for(100 * kMicrosecond);
        return pass_of(driver, kRx, kForce);
    }
};

TEST_F(W_QUE_21, HostWantsRun) {
    RingDriver driver;
    const PassRecord pass = pass_with_force(driver, true);
    trigger(driver.queue_value(kRx, REG_Q_HOST) == 1, "a stuck chain in a queue that shall run");
    EXPECT_EQ(commands_in(pass, kRx), (Values{kForce, kResume}));
    EXPECT_EQ(commands(driver, kRx), (Values{kStop, kAbort, kForce, kResume}));
    EXPECT_EQ(driver.card().next_fetch(kRx), 0U);
    driver.finish(RingDriver::Chains::none);
}

TEST_F(W_QUE_21, NeighborHostWantsRest) {
    RingDriver driver;
    const PassRecord pass = pass_with_force(driver, false);
    trigger(driver.queue_value(kRx, REG_Q_HOST) == 0, "a stuck chain in a queue that shall rest");
    EXPECT_EQ(commands_in(pass, kRx), (Values{kForce}));
    EXPECT_EQ(commands(driver, kRx), (Values{kStop, kAbort, kForce}));
    driver.finish(RingDriver::Chains::none);
}

/// (a) of W-RAC-13: the write of the used index ends around ABORT at the deadline.
class W_RAC_13_Abort : public RecoveryRow {};

TEST_F(W_RAC_13_Abort, EndsAtAbort) {
    RingDriver driver;
    stick(driver, DmaStep::index);
    before_command(driver, kTx, kAbort, [&] { driver.finish_dma(kTx, 0, DmaStep::index); });
    switch_off(driver);
    driver.run_to(30 * kMillisecond);
    trigger(driver.record().of(Observed::dma_end, kTx).size() == 3,
            "an end between the read of STOPPING and ABORT");
    EXPECT_EQ(commands(driver, kTx), (Values{kStop, refused(kAbort, 13)}));
    EXPECT_EQ(driver.queue_value(kTx, REG_Q_STATE), kHalted);
    EXPECT_EQ(driver.memory().used(kTx), 1U);
    EXPECT_EQ(driver.record().of(Observed::notify, kTx).size(), 1U);
    EXPECT_EQ(driver.counter(kSent), 1U);
    EXPECT_EQ(driver.counter(kDiscardedToSend), 0U);
    EXPECT_EQ(driver.queue_value(kTx, REG_Q_BYTES), 60U);
    expect_no_trace_of_misuse(driver);
    driver.finish();
}

TEST_F(W_RAC_13_Abort, NeighborEndsBehindAbort) {
    RingDriver driver;
    stick(driver, DmaStep::index);
    after_command(driver, kTx, kAbort, [&] { driver.finish_dma(kTx, 0, DmaStep::index); });
    switch_off(driver);
    driver.run_to(30 * kMillisecond);
    trigger(driver.record().of(Observed::dma_end, kTx).size() == 3, "an end behind ABORT");
    EXPECT_EQ(commands(driver, kTx), (Values{kStop, kAbort}));
    EXPECT_EQ(driver.queue_value(kTx, REG_Q_STATE), kHalted);
    expect_discarded(driver);
    expect_no_trace_of_misuse(driver);
    driver.finish(RingDriver::Chains::none);
}

/// (b) of W-RAC-13: the same around FORCE.
class W_RAC_13_Force : public RecoveryRow {};

TEST_F(W_RAC_13_Force, EndsAtForce) {
    RingDriver driver;
    stick(driver, DmaStep::index);
    before_command(driver, kTx, kForce, [&] { driver.finish_dma(kTx, 0, DmaStep::index); });
    switch_off(driver);
    driver.run_to(50 * kMillisecond);
    trigger(driver.record().of(Observed::dma_end, kTx).size() == 3,
            "an end between the read of ABORTING and FORCE");
    EXPECT_EQ(commands(driver, kTx), (Values{kStop, kAbort, refused(kForce, 13)}));
    EXPECT_EQ(driver.queue_value(kTx, REG_Q_STATE), kHalted);
    expect_discarded(driver);
    expect_no_trace_of_misuse(driver);
    driver.finish(RingDriver::Chains::none);
}

TEST_F(W_RAC_13_Force, NeighborEndsBehindForce) {
    RingDriver driver;
    stick(driver, DmaStep::index);
    after_command(driver, kTx, kForce, [&] { driver.finish_dma(kTx, 0, DmaStep::index); });
    switch_off(driver);
    driver.run_to(50 * kMillisecond);
    trigger(driver.record().of(Observed::dma_end, kTx).size() == 3, "an end behind FORCE");
    EXPECT_EQ(commands(driver, kTx), (Values{kStop, kAbort, kForce}));
    expect_discarded(driver);
    expect_no_trace_of_misuse(driver);
    driver.finish(RingDriver::Chains::none);
}

/// The host wants the queue to run, so the firmware goes on in the same pass.
TEST_F(W_RAC_13_Force, EndsAtForceInARecovery) {
    RingDriver driver;
    stick(driver, DmaStep::index);
    before_command(driver, kTx, kForce, [&] { driver.finish_dma(kTx, 0, DmaStep::index); });
    driver.run_to(80 * kMillisecond);
    trigger(driver.record().of(Observed::dma_end, kTx).size() >= 3,
            "the same in a queue that the host does not switch off");
    EXPECT_EQ(commands(driver, kTx), (Values{kStop, kAbort, refused(kForce, 13), kResume}));
    const PassRecord pass = pass_of(driver, kTx, kResume);
    EXPECT_EQ(commands_in(pass, kTx), (Values{kForce, kResume}));
    EXPECT_EQ(pass.written(spec::queue_reg(kTx, REG_Q_RATE)), (Values{9'765}));
    EXPECT_EQ(pass.written(spec::queue_reg(kTx, REG_Q_BURST)), (Values{3'036}));
    expect_fetched_at_resume(driver, {0});
    EXPECT_EQ(driver.counter(kDiscardedToSend), 1U);
    expect_no_trace_of_misuse(driver);
    driver.finish(RingDriver::Chains::none);
}

/// The part of W-RAC-19 with ABORT and without a reset, on the device alone.
class W_RAC_19_Abort : public Row {
  protected:
    static constexpr std::uint64_t kChange = 50'000;  ///< C

    /// The classification of a frame of 64 bytes ends at this time, and ABORT is at C.
    static std::uint64_t abort_around(RingDevice& device, std::uint64_t begin, std::uint64_t ends) {
        device.latencies().normal_ns = kLongDma;
        device.start(kRx, 0);
        device.mark();
        const std::uint64_t frame = device.card().receive(
            numbered_frame(64, 0), device.card().now_ns() + begin, ends - begin);
        device.run_to(kChange);
        device.write(kRx, REG_Q_CMD, kAbort);
        device.run_to(kMillisecond);
        return frame;
    }
    static std::uint32_t value(RingDevice& device, std::uint32_t offset) {
        return device.card().peek(REG_QUEUE_BASE + offset);
    }
    static std::uint32_t counter(RingDevice& device, std::uint32_t number) {
        return device.card().peek(0x500 + (4 * number));
    }
    static void expect_end(RingDevice& device) {
        EXPECT_EQ(value(device, REG_Q_STATE), kHalted);
        EXPECT_EQ(device.memory().used(kRx), 0U);
        EXPECT_EQ(device.record().count(Observed::notify), 0U);
        EXPECT_EQ(counter(device, kReceived), 1U);
        EXPECT_EQ(counter(device, kDelivered), 0U);
        device.bench().finish({nic::checks::CheckId::harness, nic::checks::CheckId::registers,
                               nic::checks::CheckId::count});
    }
    void expect_discarded(std::uint64_t ends, std::string_view what) {
        RingDevice device;
        const std::uint64_t frame = abort_around(device, 40'000, ends);
        trigger(device.record().count(Observed::classify_end) == 1, what);
        EXPECT_EQ(device.record().times(Observed::fetch, kRx), (Times{ends}));
        EXPECT_EQ(device.memory().read(buffer(kRx, 0), 76), received(numbered_frame(64, 0)));
        EXPECT_EQ(device.record().times(Observed::discard, kRx), (Times{ends + kLongDma}));
        EXPECT_EQ(device.record().outcome(frame), kDiscard);
        EXPECT_EQ(counter(device, kDiscarded), 1U);
        EXPECT_EQ(device.card().next_fetch(kRx), 0U);
        expect_end(device);
    }
    void expect_no_queue(std::uint64_t begin, std::uint64_t ends, std::string_view what) {
        RingDevice device;
        const std::uint64_t frame = abort_around(device, begin, ends);
        trigger(device.record().count(Observed::classify_end) == 1, what);
        EXPECT_EQ(device.record().count(Observed::fetch), 0U);
        EXPECT_EQ(device.record().outcome(frame), kNoQueue);
        EXPECT_EQ(counter(device, kDropQueue), 1U);
        EXPECT_EQ(device.card().next_fetch(kRx), 0U);
        expect_end(device);
    }
};

TEST_F(W_RAC_19_Abort, EndsBefore) {
    expect_discarded(kChange - 100, "a classification that ends 100 before ABORT");
}
TEST_F(W_RAC_19_Abort, EndsAtTheSameTime) {
    expect_discarded(kChange, "a classification that ends at the time of ABORT");
}
TEST_F(W_RAC_19_Abort, EndsAfter) {
    expect_no_queue(40'000, kChange + 100, "a classification that ends 100 after ABORT");
}
TEST_F(W_RAC_19_Abort, ArrivesAtTheSameTime) {
    expect_no_queue(kChange, kChange, "a frame that arrives at the time of ABORT");
}

/// When the link falls and comes back during a reset, and what the host hears of it.
struct LinkInAReset {
    std::string_view name;
    bool behind_done = false;  ///< Behind RESET_DONE, or between RESET_REQ and RESET_DONE.
    bool comes_back = false;   ///< Still before DRIVER_OK.
    bool second_reset = false;
};

class W_RST_07 : public RecoveryRow, public testing::WithParamInterface<LinkInAReset> {
  protected:
    static std::uint32_t status(RingDriver& driver) { return driver.card().peek(REG_HOST_STATUS); }
    static Times notices(const RingDriver& driver) {
        Times times;
        for (const nic::Observation& entry : driver.record().all()) {
            if (entry.kind == Observed::config_notify) {
                times.push_back(entry.time_ns - driver.marked_ns());
            }
        }
        return times;
    }
    /// The link changes, and the firmware shows it. The host hears nothing without DRIVER_OK.
    static void change_link(RingDriver& driver, bool up) {
        driver.card().set_link(up, up ? 10'000'000 : 0);
        driver.run_for(100 * kMicrosecond);
        EXPECT_EQ(status(driver), up ? 1U : 0U);
        EXPECT_EQ(notices(driver), Times{});
    }
};

TEST_P(W_RST_07, NotifiedAtDriverOk) {
    const LinkInAReset& row = GetParam();
    RingDriver driver;
    if (!row.behind_done) {
        // A stuck frame keeps the reset from its end for 20 ms.
        driver.latencies().set(kRx, 0, DmaStep::data, kStuck);
        driver.receive(numbered_frame(64, 0));
        driver.run_for(10 * kMicrosecond);
    }
    driver.mark();
    driver.card().request_reset();
    driver.run_to(kMillisecond);
    trigger(written(driver, REG_RESET_DONE).size() == (row.behind_done ? 1U : 0U),
            "the link falls during a reset");
    change_link(driver, false);
    if (row.comes_back) {
        change_link(driver, true);
    }
    driver.run_to(30 * kMillisecond);
    if (row.second_reset) {
        driver.card().request_reset();
        driver.run_for(kMillisecond);
    }
    const std::uint64_t rise_ns = driver.card().now_ns() - driver.marked_ns();
    driver.connect_again({});
    driver.run_for(10 * kMillisecond);
    EXPECT_EQ(status(driver), row.comes_back ? 1U : 0U);
    EXPECT_EQ(notices(driver), row.second_reset ? Times{} : Times{rise_ns});
    driver.finish(RingDriver::Chains::none);
}

INSTANTIATE_TEST_SUITE_P(
    Link, W_RST_07,
    testing::Values(LinkInAReset{.name = "BehindResetDone", .behind_done = true},
                    LinkInAReset{.name = "BeforeResetDone"},
                    LinkInAReset{.name = "DownAndUp", .behind_done = true, .comes_back = true},
                    LinkInAReset{
                        .name = "BeforeASecondReset", .behind_done = true, .second_reset = true}),
    [](const auto& row) { return std::string{row.param.name}; });

/// The firmware shows the change only behind DRIVER_OK: one notification, with the write.
TEST_F(W_RST_07, ShownBehindDriverOk) {
    RingDriver driver;
    driver.mark();
    driver.card().request_reset();
    driver.run_to(kMillisecond);
    trigger(written(driver, REG_RESET_DONE).size() == 1, "the link falls right before DRIVER_OK");
    driver.card().set_link(false, 0);
    driver.connect_again({});
    driver.run_for(10 * kMillisecond);
    EXPECT_EQ(written(driver, REG_HOST_STATUS), (Values{0}));
    EXPECT_EQ(notices(driver), write_times(driver, REG_HOST_STATUS));
    driver.finish(RingDriver::Chains::none);
}

/// A change before the reset is notified at once, and not again.
TEST_F(W_RST_07, NeighborUnchangedDuringTheReset) {
    RingDriver driver;
    driver.mark();
    driver.card().set_link(false, 0);
    std::uint32_t seen = 1;
    driver.bench().on_entry = [&](const nic::Observation& entry) {
        if (entry.kind == Observed::config_notify) {
            seen = driver.card().peek(REG_HOST_STATUS);
        }
    };
    driver.run_to(kMillisecond);
    trigger(written(driver, REG_HOST_STATUS).size() == 1, "the link falls while the driver runs");
    EXPECT_EQ(notices(driver), write_times(driver, REG_HOST_STATUS));
    EXPECT_EQ(seen, 0U);
    driver.card().request_reset();
    driver.run_to(2 * kMillisecond);
    driver.connect_again({});
    driver.run_to(10 * kMillisecond);
    EXPECT_EQ(notices(driver).size(), 1U);
    driver.finish(RingDriver::Chains::none);
}

}  // namespace
}  // namespace directed
