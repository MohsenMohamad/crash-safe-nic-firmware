#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string_view>
#include <vector>

#include "bench.hpp"
#include "driver.hpp"
#include "host/checks/check.hpp"
#include "host/checks/spec.hpp"
#include "interface/firmware_units.h"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"
#include "life_row.hpp"
#include "ring_driver.hpp"
#include "ring_row.hpp"
#include "rings.hpp"
#include "traffic.hpp"

// Queues that stop, wait for a deadline and run again: W-QUE-02, W-QUE-05, W-QUE-06,
// W-QUE-16, W-QUE-20, W-QUE-22, W-LOP-10, W-RAC-03, W-RAC-13, W-RAC-18, W-RAC-20.
namespace directed {
namespace {

namespace spec = nic::checks::spec;
using nic::DmaStep;
using nic::Observed;

constexpr std::uint32_t kRx = 0;
constexpr std::uint32_t kTx = 1;
constexpr std::uint32_t kControlQueue = 8;
constexpr std::uint64_t kLongDma = 200'000;

class W_QUE_02 : public LifeRow {
  protected:
    /// One frame of 60 bytes that has left, and only the write of the used index is not
    /// over. The host switches the queue off, and the row runs to this long after the first
    /// read of STOPPING.
    static void stop_and_wait(RingDriver& driver, std::uint64_t after_ns) {
        driver.latencies().set(kTx, DmaStep::index, kStuck);
        driver.offer(kTx, numbered_frame(60, 0));
        driver.doorbell(kTx);
        driver.run_for(10 * kMicrosecond);
        driver.mark();
        driver.card().set_host_enable(kTx, false);
        driver.run_for(100 * kMicrosecond);
        driver.run_to(first_read_ns(driver, kTx, kStopping) + after_ns);
    }
};

TEST_F(W_QUE_02, EndsBeforeTheDeadline) {
    RingDriver driver;
    stop_and_wait(driver, kDeadline - (101 * kMicrosecond));
    trigger(driver.memory().used(kTx) == 0, "a used index 19,899 us late");
    driver.finish_dma(kTx, 0, DmaStep::index);
    EXPECT_EQ(driver.queue_value(kTx, REG_Q_STATE), kHalted);
    driver.run_for(5 * kMillisecond);
    EXPECT_EQ(commands(driver, kTx), (Values{kStop}));
    EXPECT_EQ(driver.memory().used(kTx), 1U);
    EXPECT_EQ(driver.record().of(Observed::notify, kTx).size(), 1U);
    EXPECT_EQ(driver.counter(kDiscardedToSend), 0U);
    driver.finish();
}

TEST_F(W_QUE_02, NeighborEndsAtTheDeadline) {
    RingDriver driver;
    stop_and_wait(driver, kDeadline);
    trigger(driver.memory().used(kTx) == 0, "a used index 20,000 us late");
    driver.finish_dma(kTx, 0, DmaStep::index);
    driver.run_for(5 * kMillisecond);
    // With ABORT or without it. The chain is returned or discarded, never both.
    EXPECT_EQ(driver.queue_value(kTx, REG_Q_STATE), kHalted);
    EXPECT_EQ(driver.memory().used(kTx) + driver.counter(kDiscardedToSend), 1U);
    EXPECT_EQ(driver.memory().used(kTx), driver.counter(kSent));
    EXPECT_EQ(total(driver, kForce), 0U);
    driver.finish();
}

class W_QUE_02_Unit : public Row {};

TEST_F(W_QUE_02_Unit, Comparison) {
    trigger(true, "19,999, 20,000 and 20,001 us, also over the wrap of TIME_US");
    for (const std::uint32_t begin : {0U, 5'000'000U, 0xFFFFD8F0U, 0xFFFFB1E0U, 0xFFFFFFFFU}) {
        const std::uint32_t deadline = begin + 20'000;
        EXPECT_FALSE(hal_time_reached(begin + 19'999, deadline)) << begin;
        EXPECT_TRUE(hal_time_reached(begin + 20'000, deadline)) << begin;
        EXPECT_TRUE(hal_time_reached(begin + 20'001, deadline)) << begin;
    }
}

class W_QUE_05 : public LifeRow {
  protected:
    static void switch_off_with(RingDriver& driver, std::uint64_t data_ns) {
        driver.latencies().set(kTx, DmaStep::data, data_ns);
        driver.offer(kTx, numbered_frame(60, 0));
        driver.doorbell(kTx);
        driver.run_for(kMicrosecond);
        driver.mark();
        driver.card().set_host_enable(kTx, false);
    }
};

TEST_F(W_QUE_05, StuckChain) {
    RingDriver driver;
    switch_off_with(driver, kStuck);
    trigger(driver.queue_value(kTx, REG_Q_INFLIGHT) == 1, "a stuck chain at the disable");
    run_until_state(driver, kTx, kHalted);
    driver.run_for(100 * kMicrosecond);
    EXPECT_EQ(commands(driver, kTx), (Values{kStop, kAbort, kForce}));
    EXPECT_LT(time_of(driver, kTx, kStop), 3'400 * kMicrosecond);
    EXPECT_GE(time_of(driver, kTx, kAbort), 20 * kMillisecond);
    EXPECT_GE(time_of(driver, kTx, kForce), 40 * kMillisecond);
    EXPECT_LT(time_of(driver, kTx, kForce), 60 * kMillisecond);
    expect_at_deadline(driver, kTx, kAbort);
    expect_at_deadline(driver, kTx, kForce);
    EXPECT_EQ(driver.counter(kDiscardedToSend), 1U);
    EXPECT_EQ(driver.memory().used(kTx), 0U);
    // CHK-TIME must have judged both, or a check that never ran would look like a good one.
    EXPECT_GE(driver.bench().suite().time().deadlines(), 2U)
        << "CHECK CHK-HARNESS | R-06 | deadlines that nobody judged";
    driver.finish(RingDriver::Chains::none);
}

TEST_F(W_QUE_05, NeighborLongestLatency) {
    RingDriver driver;
    switch_off_with(driver, kLongest);
    trigger(driver.queue_value(kTx, REG_Q_INFLIGHT) == 1, "a chain of 200 us at the disable");
    driver.run_to(60 * kMillisecond);
    EXPECT_EQ(driver.queue_value(kTx, REG_Q_STATE), kHalted);
    EXPECT_EQ(commands(driver, kTx), (Values{kStop}));
    EXPECT_EQ(driver.memory().used(kTx), 1U);
    driver.finish();
}

class W_QUE_06 : public LifeRow {
  protected:
    static void stop_with_a_slow_chain(RingDriver& driver) {
        driver.latencies().set(kTx, 0, DmaStep::data, kLongDma);
        driver.mark();
        driver.offer(kTx, numbered_frame(60, 0));
        driver.doorbell(kTx);
        driver.run_to(50 * kMicrosecond);
        driver.card().set_host_enable(kTx, false);
        driver.run_to(100 * kMicrosecond);
    }
};

TEST_F(W_QUE_06, EnabledAgainWhileStopping) {
    RingDriver driver;
    stop_with_a_slow_chain(driver);
    trigger(driver.queue_value(kTx, REG_Q_STATE) == kStopping, "an enable during STOPPING");
    driver.card().set_host_enable(kTx, true);
    driver.offer(kTx, numbered_frame(60, 1));
    driver.doorbell(kTx);
    driver.run_to(kMillisecond);
    EXPECT_EQ(commands(driver, kTx), (Values{kStop, kResume}));
    // 200,000 for the data, 48 on the wire, 1,000 for the used index.
    EXPECT_GE(time_of(driver, kTx, kResume), 201'048U);
    EXPECT_EQ(driver.record().times(Observed::fetch, kTx),
              (Times{0, time_of(driver, kTx, kResume)}));
    EXPECT_EQ(driver.memory().used(kTx), 2U);
    EXPECT_EQ(driver.counter(kSent), 2U);
    expect_running(driver, kTx);
    driver.finish();
}

TEST_F(W_QUE_06, NeighborStaysOff) {
    RingDriver driver;
    stop_with_a_slow_chain(driver);
    trigger(driver.queue_value(kTx, REG_Q_STATE) == kStopping, "no enable during STOPPING");
    driver.offer(kTx, numbered_frame(60, 1));
    driver.doorbell(kTx);
    driver.run_to(30 * kMillisecond);
    EXPECT_EQ(commands(driver, kTx), (Values{kStop}));
    EXPECT_EQ(driver.queue_value(kTx, REG_Q_STATE), kHalted);
    EXPECT_EQ(driver.memory().used(kTx), 1U);
    driver.finish();
}

class W_QUE_16 : public LifeRow {
  protected:
    /// Does this in the instant after the clear of the pending bit of the queue.
    static void behind_the_clear(RingDriver& driver, std::function<void()> act) {
        driver.bench().on_after = [act = std::move(act),
                                   done = false](const nic::Access& access) mutable {
            if (!done && access.write && access.address == spec::reg(REG_QUEUE_PENDING) &&
                (access.value & spec::bit(kTx)) != 0) {
                done = true;
                act();
            }
        };
        driver.card().raise_queue(kTx);
    }
    /// How often the bit was set by a change, and how many passes served the queue.
    static std::size_t served(const RingDriver& driver) {
        return static_cast<std::size_t>(std::ranges::count_if(
            passes(driver), [](const PassRecord& pass) { return pass.queues == spec::bit(kTx); }));
    }
};

TEST_F(W_QUE_16, OffAndOnAgain) {
    RingDriver driver;
    std::optional<std::uint32_t> pending;
    behind_the_clear(driver, [&] {
        driver.card().set_host_enable(kTx, false);
        driver.card().set_host_enable(kTx, true);
        pending = driver.card().peek(REG_QUEUE_PENDING);
    });
    driver.run_for(kMillisecond);
    trigger(pending.has_value(), "off and on between the clear and the read");
    EXPECT_EQ(pending, spec::bit(kTx));
    EXPECT_EQ(served(driver), 2U);
    EXPECT_EQ(commands(driver).size(), 0U);
    expect_running(driver, kTx);
    driver.finish(RingDriver::Chains::none);
}

TEST_F(W_QUE_16, NeighborOff) {
    RingDriver driver;
    bool off = false;
    behind_the_clear(driver, [&] {
        driver.card().set_host_enable(kTx, false);
        off = true;
    });
    driver.run_for(kMillisecond);
    trigger(off, "off between the clear and the read");
    EXPECT_EQ(commands(driver, kTx), (Values{kStop}));
    EXPECT_EQ(driver.queue_value(kTx, REG_Q_STATE), kHalted);
    driver.finish(RingDriver::Chains::none);
}

/// The first frame of virtqueue 0 sticks at the mark, and `02 00 05 00` comes 1 ms later.
class W_QUE_20 : public LifeRow {
  protected:
    static void run_with(RingDriver& driver, std::uint64_t status_ns) {
        driver.latencies().set(kRx, 0, DmaStep::data, kStuck);
        driver.latencies().set(kControlQueue, 0, DmaStep::status, status_ns);
        driver.mark();
        driver.receive(numbered_frame(60, 0));
        driver.run_to(kMillisecond);
        driver.post(add_vlan(5));
        driver.run_to(230 * kMillisecond);
    }
    /// The time of the first write of the status byte.
    static std::uint64_t status_ns(const RingDriver& driver) {
        const Times writes = driver.record().times(Observed::guest_write, kControlQueue);
        return writes.empty() ? ~std::uint64_t{0} : writes.front();
    }
    static void expect_one_answer(RingDriver& driver) {
        EXPECT_EQ(commands(driver, kRx), (Values{kStop, kAbort, kForce, kResume}));
        EXPECT_EQ(driver.status(), kOk);
        EXPECT_EQ(driver.memory().used(kControlQueue), 1U);
        EXPECT_EQ(driver.record().of(Observed::used_element, kControlQueue).size(), 1U);
        EXPECT_EQ(driver.memory().element(kControlQueue, 0), (Element{.head = 0, .length = 1}));
        EXPECT_EQ(driver.record().of(Observed::notify, kControlQueue).size(), 1U);
        driver.finish();
    }
};

TEST_F(W_QUE_20, StatusByteSticksToo) {
    RingDriver driver;
    run_with(driver, kStuck);
    trigger(!driver.bench().answers().empty(), "an answer whose status byte sticks");
    EXPECT_LT(status_ns(driver), 216 * kMillisecond);
    EXPECT_EQ(commands(driver, kControlQueue), (Values{kStop, kAbort, kForce, kResume}));
    EXPECT_EQ(driver.record().values(Observed::fetch, kControlQueue), (Values{0, 0}));
    // The command runs twice, which changes nothing the second time.
    EXPECT_EQ(driver.bench().answers(), (Values{1, 2}));
    EXPECT_EQ(driver.generation(), 2U);
    expect_one_answer(driver);
}

TEST_F(W_QUE_20, NeighborStatusByteFast) {
    RingDriver driver;
    run_with(driver, 1'000);
    trigger(driver.bench().answers().size() == 1, "an answer behind a stuck frame");
    EXPECT_LT(status_ns(driver), 121 * kMillisecond);
    EXPECT_EQ(commands(driver, kControlQueue), Values{});
    EXPECT_EQ(driver.generation(), 1U);
    expect_one_answer(driver);
}

class W_QUE_22 : public LifeRow {
  protected:
    static constexpr std::uint32_t kAge = spec::queue_reg(kTx, REG_Q_AGE_US);

    /// The element of the chain is stuck. It begins when the data has taken `data_ns` and the frame
    /// has left, so at any time, also in the middle of a pass.
    static void stick(RingDriver& driver, std::uint64_t data_ns) {
        driver.latencies().set(kTx, 0, DmaStep::data, data_ns);
        driver.latencies().set(kTx, 0, DmaStep::element, kStuck);
        driver.offer(kTx, numbered_frame(60, 0));
        driver.run_to(kMillisecond);
        driver.doorbell(kTx);
    }
    /// The latency of the data with which the sweep finds an operation that is `old_ns` old. The
    /// time of its read is that of a run whose chain is not old then.
    static std::uint64_t data_for(std::uint64_t old_ns) {
        constexpr std::uint64_t kData = 14 * kMillisecond;
        RingDriver driver;
        stick(driver, kData);
        driver.run_to(34 * kMillisecond);
        std::uint64_t read_ns = 0;
        for (const std::uint64_t time_ns : driver.record().times(Observed::read, kAge)) {
            read_ns = read_ns == 0 && time_ns > 25 * kMillisecond ? time_ns : read_ns;
        }
        const auto begins = driver.record().times(Observed::dma_begin, kTx);
        driver.finish_dma(kTx, 0, DmaStep::element);
        driver.finish();
        if (begins.size() != 3 || read_ns < old_ns) {
            ADD_FAILURE() << "no sweep that reads the age of a chain";
            return 0;
        }
        return kData + read_ns - old_ns - begins[1];
    }
    /// The pass that reads this age for the first time.
    static std::optional<PassRecord> pass_with_age(const RingDriver& driver, std::uint32_t age) {
        for (const PassRecord& pass : passes(driver)) {
            if (pass.read(kAge) == age) {
                return pass;
            }
        }
        return std::nullopt;
    }
};

TEST_F(W_QUE_22, OneMicrosecondTooOld) {
    const std::uint64_t data_ns = data_for(20'001 * kMicrosecond);
    RingDriver driver;
    stick(driver, data_ns);
    driver.run_to(31 * kMillisecond);
    const auto pass = pass_with_age(driver, 20'001);
    trigger(pass.has_value(), "a sweep that reads an age of 20,001");
    EXPECT_EQ(pass.value_or(PassRecord{}).event, EVENT_TIMER);
    EXPECT_EQ(commands_in(pass.value_or(PassRecord{}), kTx), (Values{kStop}));
    driver.finish_dma(kTx, 0, DmaStep::element);
    driver.run_for(kMillisecond);
    // The recovery ends with the queue at rest, and the host still wants it to run.
    EXPECT_EQ(commands(driver, kTx), (Values{kStop, kResume}));
    EXPECT_EQ(driver.memory().used(kTx), 1U);
    expect_running(driver, kTx);
    driver.finish();
}

TEST_F(W_QUE_22, NeighborJustOldEnough) {
    const std::uint64_t data_ns = data_for((20'001 * kMicrosecond) - 1);
    RingDriver driver;
    stick(driver, data_ns);
    driver.run_to(31 * kMillisecond);
    trigger(pass_with_age(driver, 20'000).has_value(), "a sweep that reads an age of 20,000");
    driver.finish_dma(kTx, 0, DmaStep::element);
    driver.run_for(kMillisecond);
    EXPECT_EQ(commands(driver, kTx), Values{});
    driver.finish();
}

/// TIME_US passes its wrap 10 ms after power-on in the row and not at all in the neighbor.
class W_LOP_10 : public LifeRow {
  protected:
    void expect_deadline(std::uint32_t time_us, std::string_view what) {
        RingDriver::Setup setup;
        setup.options.time_us = time_us;
        RingDriver driver{setup};
        driver.latencies().set(kTx, 0, DmaStep::data, kStuck);
        driver.offer(kTx, numbered_frame(60, 0));
        driver.doorbell(kTx);
        driver.card().run_until(5 * kMillisecond);
        driver.mark();
        driver.card().set_host_enable(kTx, false);
        driver.run_to(100 * kMicrosecond);
        trigger(total(driver, kStop) == 1, what);
        driver.run_to(35 * kMillisecond);
        EXPECT_EQ(commands(driver, kTx), (Values{kStop, kAbort}));
        expect_abort(driver);
        expect_sweeps(driver);
        driver.finish_dma(kTx, 0, DmaStep::data);
        driver.run_for(kMillisecond);
        EXPECT_EQ(driver.queue_value(kTx, REG_Q_STATE), kHalted);
        driver.finish(RingDriver::Chains::none);
    }

  private:
    /// TIME_US has another start here, so the row counts from the read itself.
    static void expect_abort(const RingDriver& driver) {
        const Times reads =
            driver.record().times(Observed::read, spec::queue_reg(kTx, REG_Q_STATE));
        const std::uint64_t stop_ns = time_of(driver, kTx, kStop);
        const auto first = std::ranges::upper_bound(reads, stop_ns);
        ASSERT_NE(first, reads.end());
        const std::uint64_t abort_ns = time_of(driver, kTx, kAbort);
        EXPECT_GE(abort_ns, *first + kDeadline - kTolerance);
        EXPECT_LE(abort_ns, *first + kDeadline + kTolerance);
    }
    /// Ten milliseconds from one sweep to the next, 100 us for a pass that comes first.
    static void expect_sweeps(const RingDriver& driver) {
        std::vector<std::uint32_t> times;
        for (const PassRecord& pass : passes_of(driver)) {
            if (pass.swept) {
                times.push_back(pass.time.value_or(0));
            }
        }
        ASSERT_GE(times.size(), 3U);
        for (std::size_t i = 1; i < times.size(); ++i) {
            EXPECT_GE(times[i] - times[i - 1], 9'900U);
            EXPECT_LE(times[i] - times[i - 1], 10'100U);
        }
    }
    static std::vector<PassRecord> passes_of(const RingDriver& driver) {
        const auto all = driver.bench().start().passes;
        std::vector<PassRecord> found;
        std::ranges::copy_if(all, std::back_inserter(found),
                             [](const PassRecord& pass) { return pass.event.has_value(); });
        return found;
    }
};

TEST_F(W_LOP_10, DeadlineOverTheWrap) {
    expect_deadline(0xFFFFD8F0, "STOPPING 5 ms before the wrap of TIME_US");
}
TEST_F(W_LOP_10, NeighborNoWrap) { expect_deadline(0, "STOPPING 5 ms after power-on"); }

/// Virtqueue 1 with a frame of 200,000 at the mark, and the host switches it off 50,000
/// later. `stop_ns` is C.
class W_RAC_03 : public LifeRow {
  protected:
    static void begin(RingDriver& driver, std::size_t size, std::uint8_t frames) {
        driver.latencies().set(kTx, 0, DmaStep::data, kLongDma);
        driver.mark();
        for (std::uint8_t i = 0; i < frames; ++i) {
            driver.offer(kTx, numbered_frame(size, i));
        }
        driver.doorbell(kTx);
        driver.run_to(50 * kMicrosecond);
    }
    static void switch_off(RingDriver& driver) { driver.card().set_host_enable(kTx, false); }
    static void add(RingDriver& driver, std::uint8_t index) {
        driver.offer(kTx, numbered_frame(60, index));
        driver.doorbell(kTx);
    }
    /// All chains that were in flight end with one notification.
    static void expect_halted_at(RingDriver& driver, std::uint64_t time_ns, std::uint16_t used) {
        EXPECT_EQ(driver.queue_value(kTx, REG_Q_STATE), kHalted);
        EXPECT_EQ(driver.memory().used(kTx), used);
        EXPECT_EQ(driver.card().next_fetch(kTx), used);
        EXPECT_EQ(last(driver.record().times(Observed::used_index, kTx)), time_ns);
        EXPECT_EQ(driver.record().times(Observed::available_flags, kTx), (Times{time_ns}));
        EXPECT_EQ(driver.record().times(Observed::notify, kTx), (Times{time_ns}));
        EXPECT_EQ(driver.counter(kDiscardedToSend), 0U);
    }
    /// The host enables at 300,000, and RESUME finds these chains without a doorbell.
    static void expect_resumed(RingDriver& driver, const Values& heads, std::uint32_t sent) {
        driver.run_to(300 * kMicrosecond);
        driver.card().set_host_enable(kTx, true);
        driver.run_to(500 * kMicrosecond);
        const std::uint64_t resume_ns = time_of(driver, kTx, kResume);
        EXPECT_EQ(commands(driver, kTx), (Values{kStop, kResume}));
        const nic::checks::PassRecord pass = pass_of(driver, kTx, kResume);
        EXPECT_EQ(pass.written(spec::queue_reg(kTx, REG_Q_RATE)), (Values{9'765}));
        EXPECT_EQ(pass.written(spec::queue_reg(kTx, REG_Q_BURST)), (Values{3'036}));
        const auto fetched = driver.record().of(Observed::fetch, kTx);
        Values late;
        for (const nic::Observation& entry : fetched) {
            if (entry.time_ns - driver.marked_ns() >= resume_ns) {
                EXPECT_EQ(entry.time_ns - driver.marked_ns(), resume_ns);
                late.push_back(entry.value);
            }
        }
        EXPECT_EQ(late, heads);
        EXPECT_EQ(driver.memory().used(kTx), sent);
        EXPECT_EQ(driver.counter(kFetched), sent);
        EXPECT_EQ(driver.counter(kSent), sent);
    }
};

TEST_F(W_RAC_03, StopFirst) {
    RingDriver driver;
    begin(driver, 60, 1);
    switch_off(driver);
    driver.run_to(100 * kMicrosecond);
    trigger(driver.queue_value(kTx, REG_Q_STATE) == kStopping, "two chains behind STOP");
    add(driver, 1);
    driver.run_to(110 * kMicrosecond);
    add(driver, 2);
    driver.run_to(299 * kMicrosecond);
    EXPECT_EQ(last(driver.record().times(Observed::available_index, kTx)), 0U);
    EXPECT_EQ(driver.record().times(Observed::fetch, kTx), (Times{0}));
    EXPECT_EQ(driver.record().times(Observed::frame_sent, kTx), (Times{200'048}));
    expect_halted_at(driver, 201'048, 1);
    expect_resumed(driver, {1, 2}, 3);
    const std::uint64_t resume_ns = time_of(driver, kTx, kResume);
    EXPECT_EQ(driver.record().times(Observed::frame_sent, kTx),
              (Times{200'048, resume_ns + 1'048, resume_ns + 1'096}));
    EXPECT_EQ(driver.record().times(Observed::used_index, kTx),
              (Times{201'048, resume_ns + 2'048, resume_ns + 2'096}));
    EXPECT_EQ(driver.record().of(Observed::notify, kTx).size(), 3U);
    EXPECT_EQ(driver.queue_value(kTx, REG_Q_BYTES), 180U);
    driver.finish();
}

TEST_F(W_RAC_03, DoorbellBeforeStop) {
    RingDriver driver;
    begin(driver, 60, 1);
    before_command(driver, kTx, kStop, [&] { add(driver, 1); });
    switch_off(driver);
    driver.run_to(299 * kMicrosecond);
    const std::uint64_t stop_ns = time_of(driver, kTx, kStop);
    trigger(driver.memory().available(kTx) == 2, "a chain at the time of STOP, in front of it");
    EXPECT_EQ(driver.record().times(Observed::fetch, kTx), (Times{0, stop_ns}));
    EXPECT_EQ(driver.record().times(Observed::frame_sent, kTx), (Times{200'048, 200'096}));
    EXPECT_EQ(driver.record().times(Observed::used_index, kTx), (Times{201'048, 201'096}));
    expect_halted_at(driver, 201'096, 2);
    add(driver, 2);
    expect_resumed(driver, {2}, 3);
    driver.finish();
}

TEST_F(W_RAC_03, DoorbellBehindStop) {
    RingDriver driver;
    begin(driver, 60, 1);
    after_command(driver, kTx, kStop, [&] { add(driver, 1); });
    switch_off(driver);
    driver.run_to(299 * kMicrosecond);
    trigger(driver.memory().available(kTx) == 2, "a chain at the time of STOP, behind it");
    EXPECT_EQ(last(driver.record().times(Observed::available_index, kTx)), 0U);
    expect_halted_at(driver, 201'048, 1);
    expect_resumed(driver, {1}, 2);
    driver.finish();
}

TEST_F(W_RAC_03, NoTokensBeforeStop) {
    RingDriver driver;
    begin(driver, 1'518, 3);
    trigger(driver.queue_value(kTx, REG_Q_THROTTLED) == 1, "a third frame without tokens");
    EXPECT_EQ(driver.queue_value(kTx, REG_Q_INFLIGHT), 2U);
    switch_off(driver);
    driver.run_to(299 * kMicrosecond);
    EXPECT_EQ(driver.record().times(Observed::frame_sent, kTx), (Times{201'215, 202'430}));
    expect_halted_at(driver, 203'430, 2);
    expect_resumed(driver, {2}, 3);
    driver.finish();
}

TEST_F(W_RAC_03, NeighborChainsAfterResume) {
    RingDriver driver;
    begin(driver, 60, 1);
    switch_off(driver);
    driver.run_to(299 * kMicrosecond);
    expect_halted_at(driver, 201'048, 1);
    expect_resumed(driver, {}, 1);
    EXPECT_EQ(last(driver.record().times(Observed::available_index, kTx)),
              time_of(driver, kTx, kResume));
    trigger(driver.queue_value(kTx, REG_Q_STATE) == kRun, "two chains after RESUME");
    add(driver, 1);
    driver.run_to(510 * kMicrosecond);
    add(driver, 2);
    driver.run_for(100 * kMicrosecond);
    EXPECT_EQ(driver.record().times(Observed::fetch, kTx), (Times{0, 500'000, 510'000}));
    EXPECT_EQ(driver.memory().used(kTx), 3U);
    driver.finish();
}

/// A command for a queue that the host switches off while the firmware decides.
class W_RAC_13_Start : public LifeRow {
  protected:
    /// Virtqueue 1 with one waiting chain. It is DISABLED, or HALTED if `halted`.
    static RingDriver::Setup one_chain(bool halted) {
        return {.prepare =
                    [halted](GuestMemory& memory) {
                        if (!halted) {
                            memory.offer_transmit(kTx, 0, numbered_frame(60, 0));
                        }
                    },
                .without_enable = halted ? 0 : spec::bit(kTx)};
    }
    static void make_ready(RingDriver& driver, bool halted) {
        if (halted) {
            driver.card().set_host_enable(kTx, false);
            driver.run_for(100 * kMicrosecond);
            driver.offer(kTx, numbered_frame(60, 0));
        }
        driver.mark();
    }
    /// The host switches the queue off once, in the instant after the firmware has read that
    /// it is on.
    static void off_behind_the_read(RingDriver& driver) {
        driver.bench().on_after = [&driver, done = false](const nic::Access& access) mutable {
            if (!done && !access.write && access.address == spec::queue_reg(kTx, REG_Q_HOST) &&
                access.value == 1) {
                done = true;
                driver.card().set_host_enable(kTx, false);
            }
        };
    }
    void expect_refused(bool halted, bool at_the_command) {
        const std::uint32_t command = halted ? kResume : kStart;
        RingDriver driver{one_chain(halted)};
        make_ready(driver, halted);
        if (at_the_command) {
            before_command(driver, kTx, command,
                           [&] { driver.card().set_host_enable(kTx, false); });
        } else {
            off_behind_the_read(driver);
        }
        driver.card().set_host_enable(kTx, true);
        driver.run_to(500 * kMicrosecond);
        trigger(driver.queue_value(kTx, REG_Q_HOST) == 0, "off between the read and the command");
        EXPECT_EQ(commands(driver, kTx), (Values{refused(command, 13)}));
        EXPECT_EQ(driver.queue_value(kTx, REG_Q_STATE), halted ? kHalted : kDisabled);
        EXPECT_EQ(driver.record().of(Observed::available_index, kTx).size(), 0U);
        EXPECT_EQ(driver.record().of(Observed::fetch, kTx).size(), 0U);
        expect_no_trace_of_misuse(driver);
        driver.card().set_host_enable(kTx, true);
        driver.run_to(kMillisecond);
        EXPECT_EQ(commands(driver, kTx), (Values{refused(command, 13), command}));
        EXPECT_EQ(driver.memory().used(kTx), 1U);
        driver.finish();
    }
    void expect_accepted(bool halted) {
        const std::uint32_t command = halted ? kResume : kStart;
        RingDriver driver{one_chain(halted)};
        make_ready(driver, halted);
        after_command(driver, kTx, command, [&] { driver.card().set_host_enable(kTx, false); });
        driver.card().set_host_enable(kTx, true);
        driver.run_to(500 * kMicrosecond);
        trigger(driver.queue_value(kTx, REG_Q_HOST) == 0, "off behind the command");
        EXPECT_EQ(commands(driver, kTx), (Values{command, kStop}));
        EXPECT_EQ(driver.record().times(Observed::fetch, kTx),
                  (Times{time_of(driver, kTx, command)}));
        EXPECT_EQ(driver.queue_value(kTx, REG_Q_STATE), kHalted);
        EXPECT_EQ(driver.memory().used(kTx), 1U);
        EXPECT_EQ(driver.record().of(Observed::notify, kTx).size(), 1U);
        expect_no_trace_of_misuse(driver);
        driver.finish();
    }
};

TEST_F(W_RAC_13_Start, StartOffBehindTheRead) { expect_refused(false, false); }
TEST_F(W_RAC_13_Start, StartOffAtTheCommand) { expect_refused(false, true); }
TEST_F(W_RAC_13_Start, ResumeOffBehindTheRead) { expect_refused(true, false); }
TEST_F(W_RAC_13_Start, ResumeOffAtTheCommand) { expect_refused(true, true); }
TEST_F(W_RAC_13_Start, NeighborOffAfterStart) { expect_accepted(false); }
TEST_F(W_RAC_13_Start, NeighborOffAfterResume) { expect_accepted(true); }

class W_RAC_13_Error : public LifeRow {};

TEST_F(W_RAC_13_Error, StopStaysLegal) {
    RingDriver driver;
    std::uint32_t before = kRun;
    before_command(driver, kTx, kStop, [&] {
        driver.memory().put(kTx, 0, 256);
        driver.memory().set_available(kTx, 1);
        driver.doorbell(kTx);
        before = driver.queue_value(kTx, REG_Q_STATE);
    });
    driver.card().set_host_enable(kTx, false);
    driver.run_for(kMillisecond);
    trigger(before == kError, "a bad ring between the read of RUN and STOP");
    EXPECT_EQ(commands(driver, kTx), (Values{kStop}));
    EXPECT_EQ(driver.record().of(Observed::fetch, kTx).size(), 0U);
    EXPECT_EQ(driver.queue_value(kTx, REG_Q_STATE), kHalted);
    EXPECT_EQ(driver.queue_value(kTx, REG_Q_ERR), 2U);
    EXPECT_EQ(driver.card().next_fetch(kTx), 0U);
    expect_no_trace_of_misuse(driver);
    driver.finish(RingDriver::Chains::none);
}

/// Virtqueue 0 with a frame of 64 bytes whose used index sticks, and the host switches it
/// off. The operation ends 5,000 us after STOP, at E.
class W_RAC_18 : public LifeRow {
  protected:
    static constexpr std::uint64_t kEnd = 5 * kMillisecond;

    static std::uint64_t stop(RingDriver& driver) {
        driver.latencies().set(kRx, 0, DmaStep::index, kStuck);
        driver.receive(numbered_frame(64, 0));
        driver.run_for(10 * kMicrosecond);
        driver.mark();
        driver.card().set_host_enable(kRx, false);
        driver.run_for(100 * kMicrosecond);
        return time_of(driver, kRx, kStop) + kEnd;
    }
    static void expect_one_resume(RingDriver& driver, std::uint64_t ended) {
        driver.run_to(ended + kMillisecond);
        EXPECT_EQ(commands(driver, kRx), (Values{kStop, kResume}));
        EXPECT_EQ(driver.record().times(Observed::used_index, kRx), (Times{ended}));
        EXPECT_EQ(driver.record().times(Observed::notify, kRx), (Times{ended}));
        EXPECT_EQ(driver.counter(kDiscarded), 0U);
        EXPECT_EQ(driver.counter(kDelivered), 1U);
        driver.receive(numbered_frame(64, 1));
        driver.run_for(100 * kMicrosecond);
        EXPECT_EQ(driver.memory().used(kRx), 2U);
        EXPECT_EQ(driver.memory().element(kRx, 1), (Element{.head = 1, .length = 76}));
        expect_no_trace_of_misuse(driver);
        driver.finish();
    }
};

TEST_F(W_RAC_18, EnableBeforeTheEnd) {
    RingDriver driver;
    const std::uint64_t ended = stop(driver);
    driver.run_to(ended - 1'000);
    trigger(driver.queue_value(kRx, REG_Q_STATE) == kStopping, "an enable 1,000 before HALTED");
    driver.card().set_host_enable(kRx, true);
    driver.run_to(ended);
    driver.finish_dma(kRx, 0, DmaStep::index);
    expect_one_resume(driver, driver.record().times(Observed::used_index, kRx).at(0));
}

TEST_F(W_RAC_18, EnableAtTheEnd) {
    RingDriver driver;
    const std::uint64_t ended = stop(driver);
    driver.run_to(ended);
    trigger(driver.queue_value(kRx, REG_Q_STATE) == kStopping, "an enable at the time of HALTED");
    driver.card().set_host_enable(kRx, true);
    driver.finish_dma(kRx, 0, DmaStep::index);
    expect_one_resume(driver, ended);
}

TEST_F(W_RAC_18, EnableAfterTheEnd) {
    RingDriver driver;
    const std::uint64_t ended = stop(driver);
    driver.run_to(ended);
    driver.finish_dma(kRx, 0, DmaStep::index);
    driver.run_to(ended + 1'000);
    trigger(driver.queue_value(kRx, REG_Q_STATE) == kHalted, "an enable 1,000 after HALTED");
    driver.card().set_host_enable(kRx, true);
    expect_one_resume(driver, ended);
}

TEST_F(W_RAC_18, NeighborNoEnable) {
    RingDriver driver;
    const std::uint64_t ended = stop(driver);
    driver.run_to(ended);
    driver.finish_dma(kRx, 0, DmaStep::index);
    driver.run_to(ended + (30 * kMillisecond));
    trigger(driver.queue_value(kRx, REG_Q_HOST) == 0, "HALTED without an enable");
    EXPECT_EQ(commands(driver, kRx), (Values{kStop}));
    EXPECT_EQ(driver.queue_value(kRx, REG_Q_STATE), kHalted);
    driver.finish();
}

/// The part of W-RAC-20 with RESUME: virtqueue 1 is HALTED, and one new chain comes with
/// its doorbell around the command.
class W_RAC_20_Resume : public LifeRow {
  protected:
    static void halt(RingDriver& driver) {
        driver.card().set_host_enable(kTx, false);
        driver.run_for(100 * kMicrosecond);
        driver.mark();
    }
    static void chain(RingDriver& driver) { driver.offer(kTx, numbered_frame(60, 0)); }
    static void run(RingDriver& driver) {
        driver.card().set_host_enable(kTx, true);
        driver.run_to(500 * kMicrosecond);
    }
    /// One fetch, this long after RESUME.
    static void expect_one_fetch(RingDriver& driver, std::uint64_t after_ns) {
        EXPECT_EQ(commands(driver, kTx), (Values{kResume}));
        const std::uint64_t resume_ns = time_of(driver, kTx, kResume);
        const Times looks = driver.record().times(Observed::available_index, kTx);
        ASSERT_FALSE(looks.empty());
        EXPECT_EQ(looks.front(), resume_ns);
        EXPECT_EQ(driver.record().times(Observed::fetch, kTx), (Times{resume_ns + after_ns}));
        EXPECT_EQ(driver.memory().used(kTx), 1U);
        EXPECT_EQ(driver.counter(kSent), 1U);
        EXPECT_EQ(driver.record().of(Observed::notify, kTx).size(), 1U);
        driver.finish();
    }
    /// Does this in the instant after the access that follows RESUME, so 100 later.
    static void one_access_later(RingDriver& driver, std::function<void()> act) {
        driver.bench().on_after = [act = std::move(act),
                                   seen = 0](const nic::Access& access) mutable {
            if (seen == 0 && writes(access, kTx, kResume)) {
                seen = 1;
            } else if (seen == 1) {
                seen = 2;
                act();
            }
        };
    }
};

TEST_F(W_RAC_20_Resume, DoorbellInHalted) {
    RingDriver driver;
    halt(driver);
    chain(driver);
    driver.bench().on_after = [&](const nic::Access& access) {
        if (!access.write && access.address == spec::queue_reg(kTx, REG_Q_STATE) &&
            access.value == kHalted) {
            driver.doorbell(kTx);
        }
    };
    run(driver);
    trigger(driver.queue_value(kTx, REG_Q_STATE) == kRun, "a doorbell just before RESUME");
    expect_one_fetch(driver, 0);
}

TEST_F(W_RAC_20_Resume, DoorbellAtResume) {
    RingDriver driver;
    halt(driver);
    chain(driver);
    before_command(driver, kTx, kResume, [&] { driver.doorbell(kTx); });
    run(driver);
    trigger(driver.queue_value(kTx, REG_Q_STATE) == kRun, "a doorbell at the time of RESUME");
    expect_one_fetch(driver, 0);
}

TEST_F(W_RAC_20_Resume, DoorbellBehindResume) {
    RingDriver driver;
    halt(driver);
    chain(driver);
    after_command(driver, kTx, kResume, [&] { driver.doorbell(kTx); });
    run(driver);
    trigger(driver.queue_value(kTx, REG_Q_STATE) == kRun, "a doorbell behind RESUME");
    expect_one_fetch(driver, 0);
}

TEST_F(W_RAC_20_Resume, ChainAndDoorbellLater) {
    RingDriver driver;
    halt(driver);
    one_access_later(driver, [&] {
        chain(driver);
        driver.doorbell(kTx);
    });
    run(driver);
    trigger(driver.queue_value(kTx, REG_Q_STATE) == kRun, "a chain 100 after RESUME");
    expect_one_fetch(driver, 100);
}

TEST_F(W_RAC_20_Resume, NeighborNoDoorbell) {
    RingDriver driver;
    halt(driver);
    chain(driver);
    run(driver);
    trigger(driver.queue_value(kTx, REG_Q_STATE) == kRun, "a chain without a doorbell");
    expect_one_fetch(driver, 0);
}

}  // namespace
}  // namespace directed
