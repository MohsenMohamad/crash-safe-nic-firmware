#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "bench.hpp"
#include "driver.hpp"
#include "host/checks/check.hpp"
#include "host/reference/settings.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/settings.h"
#include "interface/testbench.hpp"
#include "ring_driver.hpp"
#include "ring_row.hpp"
#include "rings.hpp"
#include "traffic.hpp"

// When a queue notifies, on the device alone, where the test plays the CPU: W-COA-01 to
// W-COA-06, W-COA-08, W-COA-10, W-COA-11, W-RAC-05.
namespace directed {
namespace {

using nic::DmaStep;
using nic::Observed;
using nic::checks::CheckId;
using nic::reference::Coalescing;

constexpr std::uint32_t kLineRate = 10'000'000;
constexpr std::uint32_t kStopQueue = 2;
constexpr std::uint32_t kAbortQueue = 3;
constexpr std::uint32_t kLongest = 0xFFFFFFFF;
/// The watchdog bites after 100 ms.
constexpr std::uint64_t kFeedEvery = 90 * kMillisecond;

/// t0 on the clock of the device.
constexpr std::int64_t kZero = 20'000;

/// Queue 0 or 1 with a setting. All times are those of docs/verification/stage-3.md, Part 3:
/// from t0 on, and below 0 before it.
class CoalescingDevice {
  public:
    CoalescingDevice(std::uint32_t queue, const Coalescing& setting, std::uint32_t time_us = 0)
        : queue_{queue},
          device_{nic::Profile::primary,
                  {.time_us = time_us, .hw_id = {}, .interface_version = {}}} {
        device_.start(queue, kLineRate);
        write_setting(setting);
    }

    [[nodiscard]] RingDevice& device() { return device_; }
    void go_to(std::int64_t time_ns) {
        device_.card().run_until(static_cast<std::uint64_t>(kZero + time_ns));
    }
    /// The next chain has its used index at this time.
    void use(std::int64_t time_ns) { begin(time_ns - lead_ns()); }
    /// The next chain begins at one time and has its used index at the other. The index takes
    /// longer, or with `Slow::data` the data.
    enum class Slow : std::uint8_t { index, data };
    void use(std::int64_t begin_ns, std::int64_t time_ns, Slow slow = Slow::index) {
        const std::int64_t longer = time_ns - begin_ns - lead_ns();
        device_.latencies().set(queue_, chains_,
                                slow == Slow::data ? DmaStep::data : DmaStep::index,
                                static_cast<std::uint64_t>(1'000 + longer));
        begin(begin_ns);
    }
    /// COMMIT at this time.
    void commit(std::int64_t time_ns, const Coalescing& setting) {
        go_to(time_ns - 300);
        write_setting(setting);
    }
    void command(std::int64_t time_ns, std::uint32_t command) {
        go_to(time_ns);
        device_.write(queue_, REG_Q_CMD, command);
    }
    /// The next chain of the ring has a head that does not exist, and the queue looks at it.
    void find_a_bad_head(std::int64_t time_ns) {
        go_to(time_ns);
        device_.memory().put(queue_, chains_, 256);
        if (receives()) {
            device_.card().receive(numbered_frame(60, 0), device_.card().now_ns(), 0);
            return;
        }
        device_.memory().set_available(1, static_cast<std::uint16_t>(chains_ + 1));
        device_.card().ring_doorbell(1);
    }
    /// Moves on with a watchdog that is fed.
    void live_until(std::int64_t time_ns) {
        while (kZero + time_ns > now() + static_cast<std::int64_t>(kFeedEvery)) {
            device_.run_for(kFeedEvery);
            device_.bench().write(REG_WDOG_FEED, 0);
        }
        go_to(time_ns);
    }

    [[nodiscard]] bool receives() const { return queue_ == 0; }
    [[nodiscard]] std::uint32_t queue() const { return queue_; }
    [[nodiscard]] std::uint32_t state() {
        return device_.card().peek(REG_QUEUE_BASE + (queue_ * REG_QUEUE_STRIDE) + REG_Q_STATE);
    }
    [[nodiscard]] std::uint32_t error() {
        return device_.card().peek(REG_QUEUE_BASE + (queue_ * REG_QUEUE_STRIDE) + REG_Q_ERR);
    }
    [[nodiscard]] Times times(Observed kind) const {
        return RingRecord{device_.bench().entries(), kZero}.times(kind, queue_);
    }
    /// One read of the flags for each time, and as many notifications.
    void expect_notified(const Times& times_ns) const {
        EXPECT_EQ(times(Observed::available_flags), times_ns);
        EXPECT_EQ(times(Observed::notify), times_ns);
    }
    void finish() {
        device_.bench().finish(
            {CheckId::harness, CheckId::registers, CheckId::ring, CheckId::chain, CheckId::count});
    }

  private:
    [[nodiscard]] std::int64_t now() const {
        return static_cast<std::int64_t>(device_.card().now_ns());
    }
    /// From the begin of a chain to its used index: data, for a frame to send the wire, and
    /// then element and index at the same time.
    [[nodiscard]] std::int64_t lead_ns() const { return receives() ? 2'000 : 2'048; }
    void begin(std::int64_t time_ns) {
        go_to(time_ns);
        const Bytes frame = numbered_frame(60, static_cast<std::uint8_t>(chains_));
        if (receives()) {
            device_.card().receive(frame, device_.card().now_ns(), 0);
        } else {
            device_.memory().offer_transmit(queue_, chains_, frame);
            device_.card().ring_doorbell(queue_);
        }
        ++chains_;
    }
    void write_setting(const Coalescing& setting) {
        const std::uint32_t words =
            std::uint32_t{SETTINGS_BASE} + SET_COALESCING + (queue_ * SET_COALESCING_STRIDE);
        device_.bench().write(REG_TBL_CTL, 1);
        device_.card().write(words + SET_MAX_PACKETS, setting.packets);
        device_.card().write(words + SET_MAX_USECS, setting.usecs);
        device_.bench().write(REG_TBL_CTL, 2);
    }

    std::uint32_t queue_;
    std::uint16_t chains_ = 0;
    RingDevice device_;
};

/// Each row runs with a queue that receives and with one that sends.
class CoalescingRow : public Row, public testing::WithParamInterface<std::uint32_t> {
  protected:
    static constexpr Coalescing kFourInAHundred{.packets = 4, .usecs = 100};

    /// The chains were used when the row says so.
    void trigger_used(const CoalescingDevice& on, const Times& times_ns, std::string_view what) {
        trigger(on.times(Observed::used_index) == times_ns, what);
    }
    /// Chains at these times, and notifications at the others.
    void expect_for(const Coalescing& setting, const Times& used, const Times& notified,
                    std::int64_t until_ns = 300'000) {
        CoalescingDevice on{GetParam(), setting};
        for (const std::uint64_t time_ns : used) {
            on.use(static_cast<std::int64_t>(time_ns));
        }
        on.go_to(until_ns);
        trigger_used(on, used, "chains that are used at the times of the row");
        on.expect_notified(notified);
        on.finish();
    }
};

std::string name_of(const testing::TestParamInfo<std::uint32_t>& of) {
    return of.param == 0 ? "Receive" : "Transmit";
}
/// Queue 0 receives and queue 1 transmits.
const auto kBothDirections = testing::Values(0U, 1U);

class W_COA_01 : public CoalescingRow {};
INSTANTIATE_TEST_SUITE_P(Queue, W_COA_01, kBothDirections, name_of);
TEST_P(W_COA_01, ThreeChainsWaitForTheTime) {
    expect_for(kFourInAHundred, {0, 10'000, 20'000}, {100'000});
}
TEST_P(W_COA_01, NeighborFourthChain) {
    expect_for(kFourInAHundred, {0, 10'000, 20'000, 30'000}, {30'000});
}
TEST_P(W_COA_01, NeighborFifthChain) {
    expect_for(kFourInAHundred, {0, 10'000, 20'000, 30'000, 40'000}, {30'000, 140'000});
}

class W_COA_02 : public CoalescingRow {};
INSTANTIATE_TEST_SUITE_P(Queue, W_COA_02, kBothDirections, name_of);
TEST_P(W_COA_02, ChainAtTheEndOfTheTime) {
    for (const std::uint32_t packets : {4U, 5U}) {
        expect_for({.packets = packets, .usecs = 100}, {0, 10'000, 20'000, 100'000}, {100'000});
    }
}
TEST_P(W_COA_02, NeighborChainBehindTheTime) {
    expect_for(kFourInAHundred, {0, 10'000, 20'000, 101'000}, {100'000, 201'000});
}

class W_COA_03 : public CoalescingRow {};
INSTANTIATE_TEST_SUITE_P(Queue, W_COA_03, kBothDirections, name_of);
TEST_P(W_COA_03, EitherValueIsZero) {
    expect_for({.packets = 0, .usecs = 100}, {0, 10'000, 20'000}, {0, 10'000, 20'000});
    expect_for({.packets = 4, .usecs = 0}, {0, 10'000, 20'000}, {0, 10'000, 20'000});
}
TEST_P(W_COA_03, NeighborOnePacket) {
    expect_for({.packets = 1, .usecs = 100}, {0, 10'000, 20'000}, {0, 10'000, 20'000});
}

/// Three chains wait with (4, 1,000), and COMMIT changes the setting at 50,000.
class NewSettingRow : public CoalescingRow {
  protected:
    void expect_with(const Coalescing& setting, std::uint64_t notified_ns) {
        CoalescingDevice on{GetParam(), {.packets = 4, .usecs = 1'000}};
        for (const std::int64_t time_ns : {0, 10'000, 20'000}) {
            on.use(time_ns);
        }
        on.go_to(49'000);
        trigger(on.times(Observed::used_index).size() == 3 &&
                    on.times(Observed::available_flags).empty(),
                "three chains that wait at the COMMIT");
        on.commit(50'000, setting);
        on.go_to(1'500'000);
        on.expect_notified({notified_ns});
        on.finish();
    }
};

class W_COA_04 : public NewSettingRow {};
INSTANTIATE_TEST_SUITE_P(Queue, W_COA_04, kBothDirections, name_of);
TEST_P(W_COA_04, SmallerNumber) { expect_with({.packets = 3, .usecs = 1'000}, 50'000); }
TEST_P(W_COA_04, NeighborTimeInTheFuture) { expect_with({.packets = 4, .usecs = 51}, 51'000); }

class W_COA_05 : public NewSettingRow {};
INSTANTIATE_TEST_SUITE_P(Queue, W_COA_05, kBothDirections, name_of);
TEST_P(W_COA_05, TimeThatHasPassed) {
    expect_with({.packets = 4, .usecs = 50}, 50'000);
    expect_with({.packets = 4, .usecs = 20}, 50'000);
    expect_with({.packets = 0, .usecs = 0}, 50'000);
}
TEST_P(W_COA_05, NeighborLargerNumber) { expect_with({.packets = 5, .usecs = 1'000}, 1'000'000); }

class W_COA_06 : public CoalescingRow {
  protected:
    static constexpr Coalescing kLong{.packets = 2, .usecs = kLongest};
    static constexpr std::int64_t kTenSeconds = 10'000'000'000;
    /// TIME_US is 1,000 at t0.
    static constexpr std::uint32_t kTimeUs = 980;
};
INSTANTIATE_TEST_SUITE_P(Queue, W_COA_06, kBothDirections, name_of);
TEST_P(W_COA_06, LongestTime) {
    CoalescingDevice on{GetParam(), kLong, kTimeUs};
    on.use(0);
    on.go_to(0);
    EXPECT_EQ(on.device().card().peek(REG_TIME_US), 1'000U);
    on.live_until(kTenSeconds);
    trigger_used(on, {0}, "one chain");
    on.expect_notified({});
    on.live_until(4'294'967'294'999);
    on.expect_notified({});
    on.go_to(4'294'967'400'000);
    on.expect_notified({4'294'967'295'000});
    on.finish();
}
TEST_P(W_COA_06, NeighborSecondChain) {
    CoalescingDevice on{GetParam(), kLong, kTimeUs};
    on.use(0);
    on.live_until(kTenSeconds - 10'000);
    on.use(kTenSeconds);
    on.go_to(kTenSeconds + 100'000);
    trigger_used(on, {0, 10'000'000'000}, "a second chain after ten seconds");
    on.expect_notified({10'000'000'000});
    on.finish();
}

class W_COA_08 : public CoalescingRow {
  protected:
    static constexpr Coalescing kFourInAMillisecond{.packets = 4, .usecs = 1'000};

    /// A chain that waits, and one whose data ends at 30,000. STOP and ABORT come before.
    void abort_with_a_late_chain(CoalescingDevice& on, bool reset) {
        on.use(0);
        // The rest behind the data takes as long as for any chain.
        on.use(5'000, on.receives() ? 31'000 : 31'048, CoalescingDevice::Slow::data);
        on.command(10'000, kStopQueue);
        on.command(20'000, kAbortQueue);
        trigger(on.state() == kAborting, "ABORT with a chain that waits and one in flight");
        if (reset) {
            on.go_to(25'000);
            on.device().card().request_reset();
        }
        on.go_to(1'500'000);
        EXPECT_EQ(on.times(Observed::discard), (Times{30'000}));
        EXPECT_EQ(on.state(), kHalted);
    }
};
INSTANTIATE_TEST_SUITE_P(Queue, W_COA_08, kBothDirections, name_of);
TEST_P(W_COA_08, StopWithAChainThatWaits) {
    CoalescingDevice on{GetParam(), kFourInAMillisecond};
    on.use(0);
    on.command(10'000, kStopQueue);
    trigger_used(on, {0}, "STOP with a chain that waits");
    EXPECT_EQ(on.state(), kHalted);
    on.go_to(1'500'000);
    on.expect_notified({10'000});
    on.finish();
}
TEST_P(W_COA_08, NeighborAbort) {
    CoalescingDevice on{GetParam(), kFourInAMillisecond};
    abort_with_a_late_chain(on, false);
    on.expect_notified({30'000});
    on.finish();
}
TEST_P(W_COA_08, NeighborReset) {
    CoalescingDevice on{GetParam(), kFourInAMillisecond};
    abort_with_a_late_chain(on, true);
    on.expect_notified({});
    on.finish();
}

class W_COA_10 : public CoalescingRow {
  protected:
    /// The flags are `flags` until `clear_ns` and 0 afterwards.
    void expect_reads(const Coalescing& setting, const std::vector<std::int64_t>& early,
                      const std::vector<std::int64_t>& late, std::uint16_t flags,
                      std::int64_t clear_ns, const Times& reads, const Times& notified) {
        CoalescingDevice on{GetParam(), setting};
        on.device().memory().set_flags(on.queue(), flags);
        for (const std::int64_t time_ns : early) {
            on.use(time_ns);
        }
        on.go_to(clear_ns);
        on.device().memory().set_flags(on.queue(), 0);
        for (const std::int64_t time_ns : late) {
            on.use(time_ns);
        }
        on.go_to(500'000);
        trigger(on.times(Observed::used_index).size() == early.size() + late.size(),
                "chains before and behind the change of the flags");
        EXPECT_EQ(on.times(Observed::available_flags), reads);
        EXPECT_EQ(on.times(Observed::notify), notified);
        on.finish();
    }
    static constexpr Coalescing kTwoInAHundred{.packets = 2, .usecs = 100};
};
INSTANTIATE_TEST_SUITE_P(Queue, W_COA_10, kBothDirections, name_of);
TEST_P(W_COA_10, CountWithoutANotification) {
    expect_reads(kTwoInAHundred, {0, 10'000}, {200'000, 210'000}, 1, 20'000, {10'000, 210'000},
                 {210'000});
}
TEST_P(W_COA_10, TimeWithoutANotification) {
    expect_reads(kFourInAHundred, {0}, {200'000}, 1, 150'000, {100'000, 300'000}, {300'000});
}
TEST_P(W_COA_10, NeighborFlagsAreZero) {
    expect_reads(kTwoInAHundred, {0, 10'000}, {200'000, 210'000}, 0, 20'000, {10'000, 210'000},
                 {10'000, 210'000});
    expect_reads(kFourInAHundred, {0}, {200'000}, 0, 150'000, {100'000, 300'000},
                 {100'000, 300'000});
}

/// Four chains whose data has ended at 0, used at 10,000 to 40,000.
class W_COA_11 : public CoalescingRow {
  protected:
    static constexpr Coalescing kTwoInAMillisecond{.packets = 2, .usecs = 1'000};
    static constexpr std::int64_t kFirstBegin = -6'000;

    void begin_four(CoalescingDevice& on) {
        for (std::int64_t i = 0; i < 4; ++i) {
            on.use(kFirstBegin + (1'000 * i), 10'000 * (i + 1));
        }
        on.go_to(0);
        trigger(on.device().card().peek(REG_QUEUE_BASE + (on.queue() * REG_QUEUE_STRIDE) +
                                        REG_Q_INFLIGHT) == 4,
                "four chains in flight at 0");
    }
    static void expect_used(CoalescingDevice& on) {
        on.go_to(1'500'000);
        EXPECT_EQ(on.times(Observed::used_index), (Times{10'000, 20'000, 30'000, 40'000}));
        EXPECT_EQ(on.device().memory().used(on.queue()), 4U);
    }
};
INSTANTIATE_TEST_SUITE_P(Queue, W_COA_11, kBothDirections, name_of);
TEST_P(W_COA_11, CountInStopping) {
    CoalescingDevice on{GetParam(), kTwoInAMillisecond};
    begin_four(on);
    on.command(0, kStopQueue);
    expect_used(on);
    EXPECT_EQ(on.state(), kHalted);
    on.expect_notified({40'000});
    on.finish();
}
TEST_P(W_COA_11, NeighborRun) {
    CoalescingDevice on{GetParam(), kTwoInAMillisecond};
    begin_four(on);
    expect_used(on);
    on.expect_notified({20'000, 40'000});
    on.finish();
}
TEST_P(W_COA_11, NeighborError) {
    CoalescingDevice on{GetParam(), kTwoInAMillisecond};
    begin_four(on);
    on.find_a_bad_head(5'000);
    on.go_to(6'000);
    EXPECT_EQ(on.state(), kError);
    EXPECT_EQ(on.error(), 2U);
    expect_used(on);
    on.expect_notified({20'000, 40'000});
    on.finish();
}

/// Chain 1 is used at 0 and waits until 100,000. Chain 2 would be used at 150,000.
class W_RAC_05 : public CoalescingRow {
  protected:
    void expect_with(std::uint32_t command, std::int64_t time_ns, const Times& notified) {
        CoalescingDevice on{GetParam(), kFourInAHundred};
        on.use(0);
        on.use(10'000, 150'000);
        on.command(time_ns, command);
        trigger(on.state() == (command == kStopQueue ? kStopping : kAborting),
                "a queue that leaves RUN near the end of the time");
        on.go_to(500'000);
        const bool stops = command == kStopQueue;
        EXPECT_EQ(on.times(Observed::used_index), (stops ? Times{0, 150'000} : Times{0}));
        EXPECT_EQ(on.times(Observed::discard), (stops ? Times{} : Times{150'000}));
        EXPECT_EQ(on.state(), kHalted);
        on.expect_notified(notified);
        on.finish();
    }
};
INSTANTIATE_TEST_SUITE_P(Queue, W_RAC_05, kBothDirections, name_of);
TEST_P(W_RAC_05, StopBeforeTheTime) { expect_with(kStopQueue, 90'000, {150'000}); }
TEST_P(W_RAC_05, StopAtTheTime) { expect_with(kStopQueue, 100'000, {100'000, 150'000}); }
TEST_P(W_RAC_05, StopBehindTheTime) { expect_with(kStopQueue, 110'000, {100'000, 150'000}); }
TEST_P(W_RAC_05, AbortBeforeTheTime) { expect_with(kAbortQueue, 90'000, {150'000}); }
TEST_P(W_RAC_05, AbortAtTheTime) { expect_with(kAbortQueue, 100'000, {100'000}); }
TEST_P(W_RAC_05, AbortBehindTheTime) { expect_with(kAbortQueue, 110'000, {100'000}); }
TEST_P(W_RAC_05, NeighborReset) {
    CoalescingDevice on{GetParam(), kFourInAHundred};
    on.use(0);
    on.use(10'000, 150'000);
    on.command(90'000, kStopQueue);
    on.go_to(95'000);
    on.device().card().request_reset();
    on.command(96'000, kAbortQueue);
    trigger(on.state() == kAborting, "ABORT behind a reset");
    on.go_to(500'000);
    EXPECT_EQ(on.times(Observed::discard), (Times{150'000}));
    EXPECT_EQ(on.state(), kHalted);
    on.expect_notified({});
    on.finish();
}

}  // namespace
}  // namespace directed
