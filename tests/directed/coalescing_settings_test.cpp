#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <vector>

#include "bench.hpp"
#include "driver.hpp"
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

// Notifications for several chains with the commands of a driver, a recovery and a reset:
// W-COA-07, W-COA-09, W-RAC-16, W-RST-04, W-SET-08.
namespace directed {
namespace {

namespace spec = nic::checks::spec;
using nic::DmaStep;
using nic::Observed;

constexpr std::uint32_t kTx = 1;
constexpr std::uint32_t kControlQueue = 8;
constexpr std::uint32_t kPairs = 4;
constexpr std::uint32_t kLargest = 0xFFFFFFFF;
/// From the begin of a chain to its used index.
constexpr std::uint64_t kReceiveNs = 2'000;
constexpr std::uint64_t kTransmitNs = 2'048;

class CoalescingRow : public LifeRow {
  protected:
    static Times used(const RingDriver& driver, std::uint32_t queue) {
        return driver.record().times(Observed::used_index, queue);
    }
    static Times reads(const RingDriver& driver, std::uint32_t queue) {
        return driver.record().times(Observed::available_flags, queue);
    }
    static Times notified(const RingDriver& driver, std::uint32_t queue) {
        return driver.record().times(Observed::notify, queue);
    }
    /// The times since the mark.
    static std::uint64_t now(const RingDriver& driver) {
        return driver.card().now_ns() - driver.marked_ns();
    }
    static std::uint64_t commit_ns(const RingDriver& driver) {
        const auto& all = driver.bench().commits();
        return all.empty() ? 0 : all.back() - driver.marked_ns();
    }
};

class W_SET_08 : public CoalescingRow {
  protected:
    /// Three chains of queue 0 wait with (4, 1,000), and then comes this command.
    void change_with(RingDriver& driver, const Bytes& command) {
        EXPECT_EQ(driver.command(coalesce_rx(4, 1'000)), kOk);
        driver.mark();
        for (std::uint8_t i = 0; i < 3; ++i) {
            driver.run_to(std::uint64_t{i} * 10'000);
            driver.receive(numbered_frame(60, i));
        }
        driver.run_to(50'000);
        trigger(used(driver, 0) == Times{2'000, 12'000, 22'000} && reads(driver, 0).empty(),
                "three chains that wait at the command");
        driver.post(command);
        driver.run_to(1'100'000);
        EXPECT_EQ(driver.status(), kOk);
    }
};

TEST_F(W_SET_08, SmallerNumber) {
    RingDriver driver;
    change_with(driver, coalesce_rx(3, 1'000));
    EXPECT_GE(commit_ns(driver), 50'000U);
    EXPECT_EQ(notified(driver, 0), (Times{commit_ns(driver)}));
    driver.finish();
}

TEST_F(W_SET_08, NeighborVlan) {
    RingDriver driver;
    change_with(driver, add_vlan(5));
    EXPECT_GE(commit_ns(driver), 50'000U);
    EXPECT_EQ(notified(driver, 0), (Times{1'002'000}));
    driver.finish();
}

class W_COA_07 : public CoalescingRow {
  protected:
    /// Two chains in each queue, 10,000 apart, and when the queue notifies.
    static void send_two(RingDriver& driver, std::uint32_t queue) {
        driver.mark();
        for (std::uint8_t i = 0; i < 2; ++i) {
            driver.run_to(std::uint64_t{i} * 10'000);
            driver.offer(queue, numbered_frame(60, i));
            driver.doorbell(queue);
        }
        driver.run_to(200'000);
    }
    static void receive_two(RingDriver& driver, std::uint16_t pair) {
        EXPECT_EQ(driver.command(rss_config({.unclassified = pair})), kOk);
        driver.mark();
        for (std::uint8_t i = 0; i < 2; ++i) {
            driver.run_to(std::uint64_t{i} * 10'000);
            driver.receive(numbered_frame(60, i));
        }
        driver.run_to(200'000);
    }
    void expect_directions(const Bytes& tx, const Bytes& rx, const Times& sent,
                           const Times& received) {
        RingDriver driver;
        EXPECT_EQ(driver.command(tx), kOk);
        EXPECT_EQ(driver.command(rx), kOk);
        for (std::uint32_t pair = 0; pair < kPairs; ++pair) {
            const std::uint32_t transmit = (2 * pair) + 1;
            send_two(driver, transmit);
            EXPECT_EQ(used(driver, transmit), (Times{2'048, 12'048})) << "queue " << transmit;
            EXPECT_EQ(notified(driver, transmit), sent) << "queue " << transmit;
        }
        for (std::uint32_t pair = 0; pair < kPairs; ++pair) {
            receive_two(driver, static_cast<std::uint16_t>(pair));
            trigger(used(driver, 2 * pair) == Times{2'000, 12'000},
                    "two frames for the RX queue of each pair");
            EXPECT_EQ(notified(driver, 2 * pair), received) << "queue " << 2 * pair;
        }
        driver.finish();
    }
};

TEST_F(W_COA_07, Transmit) {
    expect_directions(coalesce_tx(4, 100), coalesce_rx(0, 0), {102'048}, {2'000, 12'000});
}
TEST_F(W_COA_07, NeighborReceive) {
    expect_directions(coalesce_tx(0, 0), coalesce_rx(4, 100), {2'048, 12'048}, {102'000});
}

/// A command, and a received frame whose chain is used at the same time.
class W_COA_09 : public CoalescingRow {
  protected:
    void run(RingDriver& driver) {
        EXPECT_EQ(driver.command(coalesce_tx(kLargest, kLargest)), kOk);
        EXPECT_EQ(driver.command(coalesce_rx(kLargest, kLargest)), kOk);
        driver.mark();
        driver.bench().on_before = [&driver, done = false](const nic::Access& access) mutable {
            if (!done && access.write && access.address == spec::reg(REG_CC_DONE)) {
                done = true;
                driver.receive(numbered_frame(60, 0));
            }
        };
        driver.post(add_vlan(5));
        driver.run_to(5 * kMillisecond);
        const Times expected = {first(write_times(driver, REG_CC_DONE)) + kReceiveNs};
        trigger(used(driver, 0) == expected && used(driver, kControlQueue) == expected,
                "a received frame and a command that end at the same time");
    }
};

TEST_F(W_COA_09, ControlQueueNeverWaits) {
    RingDriver driver;
    run(driver);
    EXPECT_EQ(notified(driver, kControlQueue), used(driver, kControlQueue));
    driver.finish();
}
TEST_F(W_COA_09, NeighborReceiveQueueWaits) {
    RingDriver driver;
    run(driver);
    EXPECT_EQ(driver.memory().used(0), 1U);
    EXPECT_EQ(reads(driver, 0), Times{});
    driver.finish();
}

class W_RAC_16 : public CoalescingRow {
  protected:
    static constexpr std::uint64_t kSecond = 1'000'000'000;

    /// Three chains wait for eight or a second, and the data of a fourth is stuck.
    void stick(RingDriver& driver) {
        EXPECT_EQ(driver.command(coalesce_tx(8, 1'000'000)), kOk);
        driver.latencies().set(kTx, 3, DmaStep::data, kStuck);
        driver.mark();
        for (std::uint8_t i = 0; i < 4; ++i) {
            driver.offer(kTx, numbered_frame(60, i));
        }
        driver.doorbell(kTx);
        driver.run_to(100 * kMicrosecond);
        trigger(last(used(driver, kTx)) == 2'144 && driver.memory().used(kTx) == 3 &&
                    reads(driver, kTx).empty(),
                "three chains that wait and one that is stuck");
    }
};

TEST_F(W_RAC_16, Recovery) {
    RingDriver driver;
    stick(driver);
    driver.run_to(kSecond / 2);
    ASSERT_EQ(commands(driver, kTx), (Values{kStop, kAbort, kForce, kResume}));
    const std::uint64_t force_ns = time_of(driver, kTx, kForce);
    EXPECT_EQ(notified(driver, kTx), (Times{force_ns}));
    const std::uint64_t again_ns = time_of(driver, kTx, kResume) + kTransmitNs;
    driver.run_to(again_ns + kSecond + kMillisecond);
    EXPECT_EQ(driver.record().values(Observed::fetch, kTx), (Values{0, 1, 2, 3, 3}));
    EXPECT_EQ(last(used(driver, kTx)), again_ns);
    EXPECT_EQ(driver.memory().used(kTx), 4U);
    EXPECT_EQ(notified(driver, kTx), (Times{force_ns, again_ns + kSecond}));
    EXPECT_EQ(commands(driver, kTx), (Values{kStop, kAbort, kForce, kResume}));
    EXPECT_EQ(driver.counter(kFetched), 5U);
    EXPECT_EQ(driver.counter(kSent), 4U);
    EXPECT_EQ(driver.counter(kDiscardedToSend), 1U);
    driver.finish();
}

TEST_F(W_RAC_16, NeighborReset) {
    RingDriver driver;
    stick(driver);
    driver.run_to(5 * kMillisecond);
    driver.card().request_reset();
    driver.run_to(60 * kMillisecond);
    EXPECT_EQ(commands(driver, kTx), (Values{kAbort, kForce, kRelease}));
    EXPECT_EQ(reads(driver, kTx), Times{});
    EXPECT_EQ(driver.memory().used(kTx), 3U);
    driver.finish();
}

class W_RST_04 : public CoalescingRow {
  protected:
    static constexpr std::uint32_t kQueues = 9;

    static std::size_t count_between(const RingDriver& driver, std::uint64_t from_ns,
                                     std::uint64_t to_ns, const std::vector<Observed>& kinds) {
        return static_cast<std::size_t>(
            std::ranges::count_if(driver.record().all(), [&](const nic::Observation& entry) {
                const std::uint64_t time_ns = entry.time_ns - driver.marked_ns();
                return time_ns >= from_ns && time_ns < to_ns &&
                       std::ranges::contains(kinds, entry.kind);
            }));
    }
    /// A reset while a chain waits. Then new rings with a chain in each queue, and a doorbell
    /// for each queue 2 ms before DRIVER_OK.
    void connect_with_doorbells(RingDriver& driver) {
        EXPECT_EQ(driver.command(coalesce_tx(4, 1'000)), kOk);
        driver.mark();
        driver.offer(kTx, numbered_frame(60, 0));
        driver.doorbell(kTx);
        driver.run_to(10'000);
        const std::uint64_t reset_ns = now(driver);
        driver.card().request_reset();
        driver.run_to(kMillisecond);
        const std::uint64_t done_ns = first(write_times(driver, REG_RESET_DONE));
        driver.connect_again({.driver_ok = false});
        for (std::uint32_t pair = 0; pair < kPairs; ++pair) {
            driver.offer((2 * pair) + 1, numbered_frame(60, 1));
        }
        driver.post(add_vlan(5));
        for (std::uint32_t queue = 0; queue < kQueues; ++queue) {
            driver.doorbell(queue);
        }
        driver.run_for(2 * kMillisecond);
        trigger(used(driver, kTx) == Times{kTransmitNs} && done_ns > reset_ns,
                "doorbells behind a reset with a chain that waited");
        const std::uint64_t end_ns = now(driver);
        EXPECT_EQ(
            count_between(driver, reset_ns, end_ns, {Observed::available_flags, Observed::notify}),
            0U);
        EXPECT_EQ(
            count_between(driver, done_ns, end_ns, {Observed::available_index, Observed::fetch}),
            0U);
        for (std::uint32_t queue = 0; queue < kQueues; ++queue) {
            EXPECT_EQ(driver.memory().used(queue), 0U) << "queue " << queue;
        }
    }
};

TEST_F(W_RST_04, DoorbellsBeforeDriverOk) {
    RingDriver driver;
    connect_with_doorbells(driver);
    driver.finish();
}

TEST_F(W_RST_04, NeighborBehindDriverOk) {
    RingDriver driver;
    connect_with_doorbells(driver);
    driver.mark();
    driver.card().set_driver_ok(kAllFeatures);
    driver.run_to(kMillisecond);
    EXPECT_EQ(driver.status(), kOk);
    for (const std::uint32_t queue : {1U, 3U, 5U, 7U, kControlQueue}) {
        EXPECT_EQ(driver.memory().used(queue), 1U) << "queue " << queue;
        EXPECT_EQ(notified(driver, queue), used(driver, queue)) << "queue " << queue;
    }
    driver.finish();
}

}  // namespace
}  // namespace directed
