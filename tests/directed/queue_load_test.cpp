#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include "bench.hpp"
#include "driver.hpp"
#include "host/checks/check.hpp"
#include "host/checks/journal.hpp"
#include "host/checks/spec.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"
#include "life_row.hpp"
#include "ring_driver.hpp"
#include "ring_row.hpp"
#include "rings.hpp"
#include "traffic.hpp"

// Frames that several rules drop, a long rest, and a guest that breaks its rings:
// W-SET-10, W-LOP-12, W-CPU-12.
namespace directed {
namespace {

using nic::Observed;

constexpr std::uint32_t kRx = 0;
constexpr std::uint32_t kControlQueue = 8;

/// What is wrong when a frame of 64 bytes to the address of the card arrives, and the one
/// counter that it raises.
struct Wrong {
    std::string_view name;
    std::uint32_t counter = 0;
    bool too_short = false;
    bool link_down = false;
    bool address = false;
    bool vlan = false;
    bool halted = false;
    bool reset = false;
    bool empty_ring = false;

    friend void PrintTo(const Wrong& each, std::ostream* out) { *out << each.name; }
};

constexpr std::uint32_t kDropMode = 4;
constexpr std::uint32_t kDropVlan = 5;
constexpr std::uint32_t kDropNoBuffer = 7;

std::vector<Wrong> wrong_frames() {
    std::vector<Wrong> all;
    const auto add = [&](std::string_view name, std::uint32_t counter, auto change) {
        Wrong wrong{.name = name, .counter = counter};
        change(wrong);
        all.push_back(wrong);
    };
    add("Length", kDropLength, [](Wrong& w) { w.too_short = true; });
    add("Link", kDropLink, [](Wrong& w) { w.link_down = true; });
    add("Address", kDropMode, [](Wrong& w) { w.address = true; });
    add("Vlan", kDropVlan, [](Wrong& w) { w.vlan = true; });
    add("Halted", kDropQueue, [](Wrong& w) { w.halted = true; });
    add("Reset", kDropQueue, [](Wrong& w) { w.reset = true; });
    add("EmptyRing", kDropNoBuffer, [](Wrong& w) { w.empty_ring = true; });
    add("LengthAndLink", kDropLength, [](Wrong& w) { w.too_short = w.link_down = true; });
    add("LinkAndAddress", kDropLink, [](Wrong& w) { w.link_down = w.address = true; });
    add("AddressAndVlan", kDropMode, [](Wrong& w) { w.address = w.vlan = true; });
    add("VlanAndHalted", kDropVlan, [](Wrong& w) { w.vlan = w.halted = true; });
    add("ResetAndEmptyRing", kDropQueue, [](Wrong& w) { w.reset = w.empty_ring = true; });
    return all;
}

class W_SET_10 : public LifeRow, public testing::WithParamInterface<Wrong> {
  protected:
    static Bytes frame(const Wrong& wrong) {
        Bytes bytes = numbered_frame(wrong.too_short ? 13 : 64, 0);
        if (wrong.address) {
            bytes = to(kB, bytes);
        }
        return wrong.vlan ? tagged(bytes, 5) : bytes;
    }
    void expect_one_count(const Wrong& wrong);
};

void W_SET_10::expect_one_count(const Wrong& wrong) {
    RingDriver driver{{.receives = !wrong.empty_ring}};
    if (wrong.link_down) {
        driver.card().set_link(false, 0);
    }
    if (wrong.halted) {
        driver.card().set_host_enable(kRx, false);
    }
    driver.run_for(100 * kMicrosecond);
    driver.mark();
    if (wrong.reset) {
        driver.card().request_reset();
    }
    const std::uint64_t number = driver.receive(frame(wrong));
    driver.run_for(kMillisecond);
    trigger(driver.record().count(Observed::classify_end) == 1, "one frame with this fault");
    EXPECT_EQ(driver.counter(kReceived), 1U);
    for (std::uint32_t counter = kDelivered; counter <= kDropRingError; ++counter) {
        EXPECT_EQ(driver.counter(counter), counter == wrong.counter ? 1U : 0U)
            << "counter " << counter;
    }
    // The first five rules end the classification, the others need a queue.
    const auto outcome = wrong.counter >= kDropLength && wrong.counter <= kDropVlan
                             ? driver.bench().outcome(number)
                             : driver.record().outcome(number);
    EXPECT_EQ(outcome, wrong.counter == kDelivered ? 0U : 0x100U + wrong.counter);
    EXPECT_EQ(driver.record().of(Observed::fetch, kRx).size(), wrong.counter == kDelivered);
    driver.finish(RingDriver::Chains::none);
}

TEST_P(W_SET_10, FirstMatchCounts) { expect_one_count(GetParam()); }

INSTANTIATE_TEST_SUITE_P(, W_SET_10, testing::ValuesIn(wrong_frames()),
                         [](const testing::TestParamInfo<Wrong>& wrong) {
                             return std::string{wrong.param.name};
                         });

class W_SET_10_Frame : public W_SET_10 {};

TEST_F(W_SET_10_Frame, NeighborNothingWrong) {
    expect_one_count({.name = "Nothing", .counter = kDelivered});
}

class W_LOP_12 : public LifeRow {};

TEST_F(W_LOP_12, HundredIdleSeconds) {
    constexpr std::uint64_t kSeconds = 100;
    RingDriver driver;
    driver.bench().keep_counters_only();
    const std::uint64_t before = driver.bench().journal().sweeps();
    driver.run_to(kSeconds * 1'000 * kMillisecond);
    trigger(driver.bench().journal().sweeps() > before, "100 s without any work");
    EXPECT_EQ(driver.bench().journal().sweeps() - before, 100 * kSeconds);
    EXPECT_EQ(driver.bench().journal().losses(), 0U);
    EXPECT_EQ(driver.card().peek(REG_EVT_HEAD), 0U);
    EXPECT_EQ(driver.card().peek(REG_BOOT_COUNT), 1U);
    for (std::uint32_t queue = 0; queue <= kControlQueue; ++queue) {
        expect_running(driver, queue);
    }
    driver.finish(RingDriver::Chains::none);
}

/// The timer fires while the longest command runs, so its sweep comes late.
TEST_F(W_LOP_12, NeighborLateSweep) {
    RingDriver driver;
    const std::uint64_t due_ns = [&] {
        const auto due = driver.bench().suite().timeline().cpu.next_sweep();
        return std::uint64_t{due.value_or(0)} * kMicrosecond;
    }();
    // The slot is full 1 us behind the doorbell.
    driver.card().run_until(due_ns - (3 * kMicrosecond));
    driver.mark();
    driver.post(rss_config());
    driver.run_for(kMillisecond);
    std::uint64_t late_us = 0;
    for (const PassRecord& pass : passes(driver)) {
        late_us = pass.swept ? pass.time.value_or(0) - (due_ns / kMicrosecond) : late_us;
    }
    trigger(late_us > 5, "a sweep that a command delays");
    EXPECT_EQ(driver.status(), kOk);
    EXPECT_EQ(driver.bench().journal().losses(), 0U);
    EXPECT_EQ(driver.card().peek(REG_EVT_HEAD), 0U);
    EXPECT_EQ(driver.card().peek(REG_BOOT_COUNT), 1U);
    driver.finish();
}

/// A guest that posts what it likes. After an ERROR it switches the queue off, repairs the
/// entry and switches it on again.
class Guest {
  public:
    Guest(RingDriver& driver, std::uint64_t seed) : driver_{&driver}, random_{seed} {}

    /// One request, legal or not.
    void act() {
        const bool legal = random_() % 10 >= 3;
        illegal_ += legal ? 0 : 1;
        switch (random_() % 4) {
            case 0:
                receive(legal);
                break;
            case 1:
                command(legal);
                break;
            default:
                send(1 + (2 * static_cast<std::uint32_t>(random_() % 4)), legal);
                break;
        }
        driver_->run_for(random_() % 5'000);
    }
    [[nodiscard]] std::uint32_t illegal() const { return illegal_; }
    /// The values that Q_ERR has shown, a bit for each.
    [[nodiscard]] std::uint32_t errors() const { return errors_; }

  private:
    static constexpr std::uint16_t kRing = 256;
    static constexpr std::uint16_t kOpen = 4;

    GuestMemory& memory() { return driver_->memory(); }

    /// Lets the queue go on until few chains are open.
    void wait_for_room(std::uint32_t queue, std::uint16_t open) {
        for (int step = 0; step < 100 && static_cast<std::uint16_t>(memory().available(queue) -
                                                                    memory().used(queue)) >= open;
             ++step) {
            driver_->run_for(100 * kMicrosecond);
        }
    }

    void receive(bool legal) {
        for (; taken_ != memory().used(kRx); ++taken_) {
            const Element element = memory().element(kRx, taken_);
            memory().offer_receive(kRx, static_cast<std::uint16_t>(element.head));
        }
        const std::size_t size = 14 + (random_() % 200);
        if (legal) {
            driver_->receive(numbered_frame(size, 0));
            return;
        }
        driver_->run_for(10 * kMicrosecond);
        const std::uint16_t next = driver_->card().next_fetch(kRx);
        const std::uint16_t head = memory().read16(entry(kRx, next));
        memory().put(kRx, next, kRing);
        driver_->receive(numbered_frame(size, 0));
        repair(kRx, [&] { memory().put(kRx, next, head); });
    }

    void command(bool legal) {
        wait_for_room(kControlQueue, 1);
        if (!legal && random_() % 2 == 0) {
            break_chain(kControlQueue, add_vlan(5));
            return;
        }
        // Few of them, because the checks read the whole filter behind each command.
        const auto identifier = static_cast<std::uint16_t>(random_() % 32);
        const std::uint16_t head = head_for(kControlQueue, memory().available(kControlQueue));
        memory().offer_command(kControlQueue, head,
                               legal ? add_vlan(identifier) : add_vlan(identifier | 0x1000U));
        driver_->doorbell(kControlQueue);
    }

    void send(std::uint32_t queue, bool legal) {
        wait_for_room(queue, kOpen);
        const Bytes frame = numbered_frame(14 + (random_() % 47), 0);
        if (!legal) {
            break_chain(queue, frame);
            return;
        }
        memory().offer_transmit(queue, head_for(queue, memory().available(queue)), frame);
        driver_->doorbell(queue);
    }

    /// One of the seven ring errors, and then the good chain in its place.
    void break_chain(std::uint32_t queue, const Bytes& bytes) {
        const std::uint16_t index = memory().available(queue);
        const std::uint16_t head = head_for(queue, index);
        const Descriptor good{.address = buffer(queue, head), .length = 13, .flags = 0, .next = 0};
        switch (1 + (random_() % 7)) {
            case 1:
                memory().set_available(queue, static_cast<std::uint16_t>(index + kRing + 1));
                break;
            case 2:
                memory().put(queue, index, kRing);
                memory().set_available(queue, index + 1);
                break;
            case 3:
                memory().offer(queue, head, {good});
                memory().describe(
                    queue, head,
                    {.address = good.address, .length = 13, .flags = kNext, .next = head});
                break;
            case 4:
                memory().offer(
                    queue, head,
                    {{.address = 0xFFFFFFFFFFFFFFF0, .length = 32, .flags = 0, .next = 0}});
                break;
            case 5:
                memory().offer(
                    queue, head,
                    {{.address = good.address, .length = 32, .flags = kIndirect, .next = 0}});
                break;
            case 6:
                memory().offer(
                    queue, head,
                    {{.address = good.address, .length = 32, .flags = kWritable, .next = 0}, good});
                break;
            default:
                memory().offer(queue, head,
                               {{.address = good.address, .length = 1, .flags = 0, .next = 0}});
                break;
        }
        driver_->doorbell(queue);
        repair(queue, [&] {
            memory().set_available(queue, index);
            if (queue == kControlQueue) {
                memory().offer_command(queue, head, bytes);
            } else {
                memory().offer_transmit(queue, head, bytes);
            }
        });
    }

    /// Waits for ERROR, and for the queue to halt behind the disable.
    void repair(std::uint32_t queue, const std::function<void()>& mend) {
        wait_for_state(queue, kError);
        errors_ |= 1U << driver_->queue_value(queue, REG_Q_ERR);
        driver_->card().set_host_enable(queue, false);
        wait_for_state(queue, kHalted);
        mend();
        driver_->card().set_host_enable(queue, true);
        wait_for_state(queue, kRun);
    }
    void wait_for_state(std::uint32_t queue, std::uint32_t state) {
        for (int step = 0; step < 10'000 && driver_->queue_value(queue, REG_Q_STATE) != state;
             ++step) {
            driver_->run_for(20 * kMicrosecond);
        }
        ASSERT_EQ(driver_->queue_value(queue, REG_Q_STATE), state) << "queue " << queue;
    }
    /// A command has two descriptors, so its heads are even.
    [[nodiscard]] static std::uint16_t head_for(std::uint32_t queue, std::uint16_t index) {
        const std::uint32_t head = queue == kControlQueue ? 2U * index : index;
        return static_cast<std::uint16_t>(head % kRing);
    }
    [[nodiscard]] static std::uint64_t entry(std::uint32_t queue, std::uint16_t index) {
        return available_ring(queue) + 4 + (std::uint64_t{2} * (index % kRing));
    }

    RingDriver* driver_;
    std::mt19937_64 random_;
    std::uint16_t taken_ = 0;
    std::uint32_t illegal_ = 0;
    std::uint32_t errors_ = 0;
};

class W_CPU_12 : public LifeRow {};

TEST_F(W_CPU_12, NoRequestStopsTheCpu) {
    constexpr int kRequests = 20'000;
    RingDriver driver;
    driver.bench().keep_counters_only();
    Guest guest{driver, 17};
    for (int i = 0; i < kRequests && !HasFatalFailure(); ++i) {
        guest.act();
    }
    // Q_ERR 1 to 7.
    trigger(guest.errors() == 0xFE && guest.illegal() > 5'000,
            "every ring error, and 30% of the requests illegal");
    EXPECT_EQ(driver.card().peek(REG_BOOT_COUNT), 1U);
    EXPECT_EQ(driver.card().peek(REG_FW_STATE), 1U);
    driver.finish();
}

/// The lost timer stands for a loop: nothing feeds the watchdog any more.
TEST_F(W_CPU_12, NeighborLostTimer) {
    Bench bench;
    bench.clear_start();
    bench.machine().run_until(bench.machine().now_ns() + kMillisecond);
    bench.machine().lose_next(EVENT_TIMER);
    bench.machine().run_until(bench.machine().now_ns() + (130 * kMillisecond));
    const auto starts = bench.journal().starts();
    trigger(starts.size() == 2, "a firmware that no event wakes up");
    EXPECT_EQ(starts.back().cause, 1U);
    EXPECT_EQ(bench.machine().peek(REG_BOOT_COUNT), 2U);
    bench.finish({nic::checks::CheckId::harness, nic::checks::CheckId::registers,
                  nic::checks::CheckId::restart});
}

}  // namespace
}  // namespace directed
