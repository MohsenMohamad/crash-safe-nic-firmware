// The wait of the CPU with queues that run. BEH-01: an event that a packet raises at the
// time of its arrival ends the wait at this time.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <ostream>
#include <string>
#include <vector>

#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"
#include "model/tests/frames.hpp"
#include "model/tests/guest.hpp"
#include "model/tests/recording.hpp"
#include "model/tests/stand_in.h"
#include "model/tests/traffic.hpp"

namespace nic {
namespace {

constexpr std::uint64_t kArrival = 10'000;
constexpr std::uint32_t kDelivered = 0;  // To queue 0.
constexpr std::uint32_t kNoQueue = DROP_BASE + 6;
constexpr std::uint32_t kNoBuffer = DROP_BASE + 7;
constexpr std::uint32_t kRingError = DROP_BASE + 10;

class Nobody final : public Scheduler {
  public:
    void before(const Access& /*access*/, Stimulus& /*stimulus*/) noexcept override {}
    void after(const Access& /*access*/, Stimulus& /*stimulus*/) noexcept override {}
};

/// Queues 0 and 1 run. The start sequence starts them and clears every event, and so does
/// each pass, which then waits.
class WaitTest : public testing::Test {
  public:
    static constexpr std::uint16_t RING = 8;

    WaitTest() {
        stand_in_play({.steps = start_.data(), .count = start_.size(), .handled = false},
                      {.steps = pass_.data(), .count = pass_.size(), .handled = false});
        PowerOn options;
        options.timing = &latencies_;
        machine_ = make_machine(Profile::small, options, recording_, nobody_);
        machine_->set_memory(std::array{ram_.region()});
        for (std::uint32_t queue = 0; queue < 2; ++queue) {
            rings_.emplace_back(ram_, GuestRam::BASE + (queue * DriverRing::BYTES), RING);
            machine_->set_ring(queue, rings_.back().setup());
            machine_->set_host_enable(queue, true);
        }
        machine_->set_driver_ok(0);
        machine_->run_until(kArrival - 1'000);
        EXPECT_EQ(recording_.take().back().kind, Observed::wait_begin);
    }

    /// Offers a buffer that fits every frame of these tests, in descriptor `index`.
    void offer_buffer(std::uint16_t index = 0) {
        rings_.at(0).describe(index, {.address = kBuffer, .length = 1'600, .flags = kWrite});
        rings_.at(0).offer(index);
    }
    /// RNG-13: the ring has no such descriptor.
    void offer_bad_head() { rings_.at(0).offer(RING); }

    void receive(std::uint64_t classify_ns, std::uint64_t arrival_ns = kArrival) const {
        static_cast<void>(machine_->receive(frame_of(Ipv4{}), arrival_ns, classify_ns));
    }

    [[nodiscard]] Entries take(std::initializer_list<Observed> kinds) {
        Entries entries = recording_.take();
        std::erase_if(entries, [&](const Entry& entry) {
            return std::ranges::find(kinds, entry.kind) == kinds.end();
        });
        return entries;
    }
    /// How frames ended and what the CPU did.
    [[nodiscard]] Entries take_order() {
        return take({Observed::classify_begin, Observed::frame_end, Observed::pending,
                     Observed::lost, Observed::wait_end, Observed::pass_begin, Observed::write,
                     Observed::pass_end, Observed::wait_begin});
    }

    [[nodiscard]] static Entry frame_end(std::uint64_t time_ns, std::uint32_t frame,
                                         std::uint32_t result) {
        return about(time_ns, Observed::frame_end, frame, result);
    }
    /// A pass that ends a wait.
    [[nodiscard]] static Entries woken(std::uint64_t time_ns) {
        return {mark(time_ns, Observed::wait_end),
                mark(time_ns, Observed::pass_begin),
                write(time_ns, at(REG_EV_PENDING), 0xFF),
                write(time_ns + 100, at(REG_QUEUE_PENDING), 0x1F),
                mark(time_ns + 200, Observed::pass_end),
                mark(time_ns + 200, Observed::wait_begin)};
    }
    [[nodiscard]] static Entries joined(Entries first, const Entries& second) {
        first.insert(first.end(), second.begin(), second.end());
        return first;
    }

    static constexpr std::uint64_t kBuffer = GuestRam::BASE + 0x10000;

    GuestRam ram_;
    Latencies latencies_;
    Recording recording_;
    Nobody nobody_;
    std::vector<DriverRing> rings_;
    std::array<stand_in_step, 4> start_{
        stand_in_step{.address = queue_at(0, REG_Q_CMD), .value = kStartCommand, .write = true},
        stand_in_step{.address = queue_at(1, REG_Q_CMD), .value = kStartCommand, .write = true},
        stand_in_step{.address = at(REG_EV_PENDING), .value = 0xFF, .write = true},
        stand_in_step{.address = at(REG_QUEUE_PENDING), .value = 0x1F, .write = true}};
    std::array<stand_in_step, 2> pass_{
        stand_in_step{.address = at(REG_EV_PENDING), .value = 0xFF, .write = true},
        stand_in_step{.address = at(REG_QUEUE_PENDING), .value = 0x1F, .write = true}};
    std::unique_ptr<Machine> machine_;
};

/// Every cause of RNG-12 to RNG-16 that a receive queue can find.
struct BadRing {
    std::string name;
    std::uint32_t code = 0;
    std::uint16_t offered = 1;
    std::uint16_t head = 0;
    Descriptor first;
    Descriptor second;
};

/// Otherwise the test shows the bytes of the structure.
void PrintTo(const BadRing& bad, std::ostream* out) { *out << bad.name; }

class BadRings : public WaitTest, public testing::WithParamInterface<BadRing> {
  public:
    void SetUp() override {
        const BadRing& bad = GetParam();
        rings_.at(0).describe(0, bad.first);
        rings_.at(0).describe(1, bad.second);
        rings_.at(0).offer(bad.head);
        rings_.at(0).publish(bad.offered);
    }
};

std::vector<BadRing> bad_rings() {
    return {
        {.name = "PendingCount",
         .code = 1,
         .offered = WaitTest::RING + 1,
         .first = {},
         .second = {}},
        {.name = "Head", .code = 2, .head = WaitTest::RING, .first = {}, .second = {}},
        {.name = "Next",
         .code = 2,
         .first = {.address = WaitTest::kBuffer, .length = 9, .flags = kWrite | kNext, .next = 8},
         .second = {}},
        {.name = "ChainLength",
         .code = 3,
         .first = {.address = WaitTest::kBuffer, .length = 9, .flags = kWrite | kNext, .next = 0},
         .second = {}},
        {.name = "Address",
         .code = 4,
         .first = {.address = 1, .length = 9, .flags = kWrite},
         .second = {}},
        {.name = "Indirect",
         .code = 5,
         .first = {.address = WaitTest::kBuffer, .length = 16, .flags = kIndirect},
         .second = {}},
        {.name = "Order",
         .code = 6,
         .first = {.address = WaitTest::kBuffer, .length = 9, .flags = kWrite | kNext, .next = 1},
         .second = {.address = WaitTest::kBuffer, .length = 9}},
        {.name = "Size",
         .code = 7,
         .first = {.address = WaitTest::kBuffer, .length = 9},
         .second = {}},
    };
}

INSTANTIATE_TEST_SUITE_P(Causes, BadRings, testing::ValuesIn(bad_rings()),
                         [](const auto& bad) { return bad.param.name; });

TEST_P(BadRings, EndTheWaitAtTheArrival) {
    receive(0);
    machine_->run_pass();
    EXPECT_EQ(machine_->peek(queue_at(0, REG_Q_ERR) - REGISTER_BASE), GetParam().code);
    EXPECT_EQ(take_order(), joined({begin(kArrival, 0, 0), queue_event(kArrival, 0),
                                    frame_end(kArrival, 0, kRingError)},
                                   woken(kArrival)));
}

TEST_P(BadRings, EndTheWaitAtTheEndOfTheClassification) {
    receive(1);
    machine_->run_pass();
    EXPECT_EQ(machine_->peek(queue_at(0, REG_Q_ERR) - REGISTER_BASE), GetParam().code);
    EXPECT_EQ(take_order(), joined({begin(kArrival, 0, 0), queue_event(kArrival + 1, 0),
                                    frame_end(kArrival + 1, 0, kRingError)},
                                   woken(kArrival + 1)));
}

// Neither a delivered nor a dropped frame raises an event, however fast it is.
TEST_F(WaitTest, FramesWithoutAnErrorDoNotEndTheWait) {
    latencies_.set_all(0);
    offer_buffer();
    receive(0);
    receive(0);
    machine_->run_until(kArrival + 5'000);
    EXPECT_EQ(machine_->now_ns(), kArrival + 5'000);
    EXPECT_EQ(take_order(), (Entries{begin(kArrival, 0, 0), frame_end(kArrival, 0, kDelivered),
                                     begin(kArrival, 1, 0), frame_end(kArrival, 1, kNoBuffer)}));
}

// The pass has become due before the second packet arrives, which so follows its first access.
TEST_F(WaitTest, NextPacketOfThisTimeFollowsTheFirstAccess) {
    offer_bad_head();
    receive(0);
    receive(0);
    machine_->run_pass();
    Entries expected = joined(
        {begin(kArrival, 0, 0), queue_event(kArrival, 0), frame_end(kArrival, 0, kRingError)},
        woken(kArrival));
    expected.insert(expected.begin() + 6,
                    {begin(kArrival, 1, 0), frame_end(kArrival, 1, kNoQueue)});
    EXPECT_EQ(take_order(), expected);
}

TEST_F(WaitTest, ErrorOfTheSecondPacketEndsTheWait) {
    latencies_.set_all(0);
    offer_buffer();
    offer_bad_head();
    receive(0);
    receive(0);
    machine_->run_pass();
    EXPECT_EQ(take_order(), joined({begin(kArrival, 0, 0), frame_end(kArrival, 0, kDelivered),
                                    begin(kArrival, 1, 0), queue_event(kArrival, 0),
                                    frame_end(kArrival, 1, kRingError)},
                                   woken(kArrival)));
}

// What is due at T happens in run_until(T + 1), and that includes the pass.
TEST_F(WaitTest, LimitRightAfterTheArrival) {
    offer_bad_head();
    receive(0);
    machine_->run_until(kArrival);
    EXPECT_EQ(take_order(), Entries{});
    EXPECT_EQ(machine_->next_due_ns(), kArrival);
    machine_->run_until(kArrival + 1);
    EXPECT_EQ(machine_->now_ns(), kArrival + 200);
    EXPECT_EQ(take_order(), joined({begin(kArrival, 0, 0), queue_event(kArrival, 0),
                                    frame_end(kArrival, 0, kRingError)},
                                   woken(kArrival)));
}

// DEV-04 by injection: no bit, so nothing ends the wait.
TEST_F(WaitTest, LostEventDoesNotEndTheWait) {
    offer_bad_head();
    machine_->lose_next(EVENT_QUEUE);
    receive(0);
    machine_->run_until(kArrival + 5'000);
    EXPECT_EQ(take_order(),
              (Entries{begin(kArrival, 0, 0), queue_event(kArrival, 0, Observed::lost),
                       frame_end(kArrival, 0, kRingError)}));
}

// The packet arrives just when the CPU begins to wait.
TEST_F(WaitTest, ArrivalAtTheBeginOfTheWait) {
    offer_bad_head();
    machine_->raise_event(EVENT_LINK);
    const std::uint64_t pass = machine_->now_ns();
    receive(0, pass + 200);
    machine_->run_pass();
    EXPECT_EQ(take_order(), joined({event(pass, EVENT_LINK)}, woken(pass)));
    machine_->run_pass();
    EXPECT_EQ(take_order(), joined({begin(pass + 200, 0, 0), queue_event(pass + 200, 0),
                                    frame_end(pass + 200, 0, kRingError)},
                                   woken(pass + 200)));
}

// An event that is due before the arrival in the order of BEH-01 ends the wait first.
TEST_F(WaitTest, ArrivalAtTheTimeOfAnotherEventFollowsTheFirstAccess) {
    offer_bad_head();
    machine_->run_until(kArrival);
    receive(0);
    machine_->raise_event(EVENT_LINK);
    machine_->run_pass();
    Entries expected = joined({event(kArrival, EVENT_LINK)}, woken(kArrival));
    expected.insert(expected.begin() + 4, {begin(kArrival, 0, 0), queue_event(kArrival, 0),
                                           frame_end(kArrival, 0, kRingError)});
    EXPECT_EQ(take_order(), expected);
}

/// The transmit queue has two places. It finds the bad third chain when the first one ends.
class TransmitWaitTest : public WaitTest {
  public:
    static constexpr std::uint64_t kDoorbell = kArrival - 1'000;
    static constexpr std::uint64_t kOnTheWire = 480;  // 60 bytes at 1 Gbit/s.

    void ring_three() {
        for (std::uint16_t index = 0; index < 2; ++index) {
            rings_.at(1).describe(index, {.address = kBuffer, .length = 72});
            rings_.at(1).offer(index);
        }
        rings_.at(1).offer(RING);
        machine_->ring_doorbell(1);
        machine_->run_pass();
    }
    [[nodiscard]] static Entries woken_at(std::uint64_t time_ns) {
        return joined({queue_event(time_ns, 1)}, woken(time_ns));
    }
};

TEST_F(TransmitWaitTest, ErrorAtTheEndOfAnOperationEndsTheWait) {
    ring_three();
    EXPECT_EQ(take_order(), woken_at(kDoorbell + 1'000 + kOnTheWire + 1'000));
}

TEST_F(TransmitWaitTest, ErrorAtTheEndOfAnOperationWithoutLatencyEndsTheWait) {
    latencies_.set_all(0);
    ring_three();
    EXPECT_EQ(take_order(), woken_at(kDoorbell + kOnTheWire));
}

TEST_F(TransmitWaitTest, ErrorAtTheDoorbellEndsTheWait) {
    rings_.at(1).offer(RING);
    machine_->ring_doorbell(1);
    machine_->run_pass();
    EXPECT_EQ(take_order(), woken_at(kDoorbell));
}

}  // namespace
}  // namespace nic
