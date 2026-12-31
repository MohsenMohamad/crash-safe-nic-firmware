// What the scheduler makes due at the time of an access comes before the access if before()
// has done it, and after the access if after() has. BEH-01 and Scheduler.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/settings.h"
#include "interface/testbench.hpp"
#include "model/tests/frames.hpp"
#include "model/tests/guest.hpp"
#include "model/tests/recording.hpp"
#include "model/tests/stand_in.h"
#include "model/tests/traffic.hpp"

namespace nic {
namespace {

constexpr std::uint32_t kReceive = 0;
constexpr std::uint32_t kTransmit = 1;

/// Acts once, around the access at a given time.
class Once final : public Scheduler {
  public:
    void before(const Access& /*access*/, Stimulus& stimulus) noexcept override {
        act(stimulus, true);
    }
    void after(const Access& /*access*/, Stimulus& stimulus) noexcept override {
        act(stimulus, false);
    }

    std::uint64_t time_ns = 0;
    bool first = false;  ///< In before().
    std::function<void(Stimulus&)> action;

  private:
    void act(Stimulus& stimulus, bool in_before) {
        if (action && in_before == first && stimulus.now_ns() == time_ns) {
            std::exchange(action, nullptr)(stimulus);
        }
    }
};

/// The start sequence of the stand-in is the firmware here, one access every 100 ns.
/// The parameter says whether the scheduler acts in before().
class AccessOrder : public testing::TestWithParam<bool> {
  public:
    AccessOrder() {
        latencies_.set_all(0);
        latencies_.set(0, DmaStep::data, kStuck);
    }

    void play(std::vector<stand_in_step> accesses) {
        accesses_ = std::move(accesses);
        stand_in_play({.steps = accesses_.data(), .count = accesses_.size(), .handled = false},
                      {.steps = nullptr, .count = 0, .handled = false});
        PowerOn options;
        options.timing = &latencies_;
        machine_ = make_machine(Profile::small, options, recording_, once_);
        machine_->set_memory(std::array{ram_.region()});
        for (const std::uint32_t queue : {kReceive, kTransmit}) {
            rings_.emplace_back(ram_, GuestRam::BASE + (queue * DriverRing::BYTES), kEntries);
            for (std::uint16_t index = 0; index < kChains; ++index) {
                rings_.back().describe(index,
                                       {.address = kBuffers + (std::uint64_t{queue} * kBufferBytes),
                                        .length = queue == kReceive ? kBufferBytes : kShort,
                                        .flags = queue == kReceive ? kWrite : kNone});
                rings_.back().offer(index);
            }
            machine_->set_ring(queue, rings_.back().setup());
            machine_->set_host_enable(queue, true);
        }
        machine_->set_driver_ok(0);
        static_cast<void>(recording_.take());
    }
    void at_time(std::uint64_t time_ns, std::function<void(Stimulus&)> action) {
        once_.time_ns = time_ns;
        once_.first = first();
        once_.action = std::move(action);
    }
    [[nodiscard]] static bool first() { return GetParam(); }
    static void finish_data(Stimulus& stimulus) { stimulus.finish_dma(0, DmaStep::data); }

    /// The position of an entry, or the number of entries.
    static std::ptrdiff_t position(const Entries& entries, const Entry& entry) {
        return std::ranges::find(entries, entry) - entries.begin();
    }

    static constexpr std::uint16_t kEntries = 8;
    static constexpr std::uint16_t kChains = 3;
    static constexpr std::uint64_t kBuffers = GuestRam::BASE + 0x8000;
    static constexpr std::uint32_t kBufferBytes = 1'000;
    static constexpr std::uint32_t kShort = 20;  ///< Not a legal frame, so it needs no tokens.
    static constexpr std::uint16_t kNone = 0;

    GuestRam ram_;
    Latencies latencies_;
    Recording recording_;
    Once once_;
    std::vector<stand_in_step> accesses_;
    std::vector<DriverRing> rings_;
    std::unique_ptr<Machine> machine_;
};

stand_in_step command(std::uint32_t queue, std::uint32_t code) {
    return {.address = queue_at(queue, REG_Q_CMD), .value = code, .write = true};
}
stand_in_step read_state(std::uint32_t queue) {
    return {.address = queue_at(queue, REG_Q_STATE), .value = 0, .write = false};
}

INSTANTIATE_TEST_SUITE_P(Scheduler, AccessOrder, testing::Bool(),
                         [](const auto& test) { return test.param ? "Before" : "After"; });

/// R13. The chain ends in STOPPING, or the abort finds it in progress.
TEST_P(AccessOrder, EndOfAChainAndAbort) {
    play({command(kReceive, kStartCommand), command(kReceive, kStop), read_state(kReceive),
          command(kReceive, kAbort)});
    static_cast<void>(machine_->receive(to_address(kFactoryMac), 50, 0));
    at_time(300, finish_data);
    machine_->run_pass();
    const Entries entries = recording_.take();
    const Entry abort = write(300, queue_at(kReceive, REG_Q_CMD), kAbort);
    const Entry halted = level(300, queue_at(kReceive, REG_Q_STATE), kHalted);
    const Entry refused{
        .time_ns = 300, .kind = Observed::refused, .address = abort.address, .value = 13};
    EXPECT_EQ(std::ranges::contains(entries, refused), first());
    EXPECT_EQ(std::ranges::contains(entries, about(300, Observed::used_index, kReceive, 1)),
              first());
    EXPECT_EQ(std::ranges::contains(entries, about(300, Observed::discard, kReceive)), !first());
    ASSERT_TRUE(std::ranges::contains(entries, halted));
    EXPECT_EQ(position(entries, halted) < position(entries, abort), first());
    EXPECT_EQ(rings_.at(kReceive).used_index(), first() ? 1 : 0);
    EXPECT_FALSE(has_fault(entries));
}

/// A read shows everything that before() has caused.
TEST_P(AccessOrder, EndOfAChainAndRead) {
    play({command(kReceive, kStartCommand), command(kReceive, kStop), read_state(kReceive)});
    static_cast<void>(machine_->receive(to_address(kFactoryMac), 50, 0));
    at_time(200, finish_data);
    machine_->run_pass();
    EXPECT_EQ(stand_in_seen().last_read, first() ? kHalted : kStopping);
    EXPECT_EQ(machine_->peek(queue_at(kReceive, REG_Q_STATE) - REGISTER_BASE), kHalted);
}

/// R3. The small profile has two places for TX. If one becomes free before the STOP, the queue
/// still fetches its third chain.
TEST_P(AccessOrder, FreePlaceAndStop) {
    latencies_.set(0, DmaStep::data, 0);
    latencies_.set(0, DmaStep::element, kStuck);
    play({command(kTransmit, kStartCommand), read_state(kTransmit), command(kTransmit, kStop)});
    at_time(200, [](Stimulus& stimulus) { stimulus.finish_dma(0, DmaStep::element); });
    machine_->run_pass();
    EXPECT_EQ(machine_->next_fetch(kTransmit), first() ? 3 : 2);
    EXPECT_EQ(rings_.at(kTransmit).used_index(), first() ? 3 : 2);
    EXPECT_FALSE(has_fault(recording_.take()));
}

/// A frame that arrives at the time of an access still comes after it, also from before().
TEST_P(AccessOrder, ArrivalAndStop) {
    latencies_.set(0, DmaStep::data, 0);
    play({command(kReceive, kStartCommand), command(kReceive, kStop)});
    at_time(100, [](Stimulus& stimulus) {
        static_cast<void>(stimulus.receive(to_address(kFactoryMac), stimulus.now_ns(), 0));
    });
    machine_->run_pass();
    EXPECT_EQ(machine_->next_fetch(kReceive), 0);
    EXPECT_EQ(rings_.at(kReceive).used_index(), 0);
}

/// A restart in before() prevents the access, one in after() does not. What is due then comes
/// once, before the first access of the new start.
TEST_P(AccessOrder, EndOfAChainAndRestart) {
    play({command(kReceive, kStartCommand), command(kReceive, kStop), read_state(kReceive)});
    static_cast<void>(machine_->receive(to_address(kFactoryMac), 50, 0));
    at_time(200, [](Stimulus& stimulus) {
        finish_data(stimulus);
        stimulus.restart_cpu(2);
    });
    machine_->run_pass();
    machine_->run_pass();
    const Entries entries = recording_.take();
    const Entry stopping = read(200, queue_at(kReceive, REG_Q_STATE), kStopping);
    EXPECT_EQ(std::ranges::contains(entries, stopping), !first());
    const Entry used = about(200, Observed::used_index, kReceive, 1);
    EXPECT_EQ(std::ranges::count(entries, used), 1);
    const Entry again = write(first() ? 200 : 300, queue_at(kReceive, REG_Q_CMD), kStartCommand);
    ASSERT_TRUE(std::ranges::contains(entries, again));
    EXPECT_LT(position(entries, used), position(entries, again));
}

/// The three chains of the TX queue are used at START and wait for a notification.
std::vector<stand_in_step> coalesced_start() {
    const std::uint32_t own = setting(SET_COALESCING + (kTransmit * SET_COALESCING_STRIDE));
    return {{.address = at(REG_TBL_CTL), .value = 1, .write = true},
            {.address = own + SET_MAX_PACKETS, .value = 9, .write = true},
            {.address = own + SET_MAX_USECS, .value = 9, .write = true},
            {.address = at(REG_TBL_CTL), .value = 2, .write = true},
            {.address = queue_at(kTransmit, REG_Q_CMD), .value = 1, .write = true}};
}

/// The injected timer of the coalescing takes its place in BEH-01 too.
TEST_P(AccessOrder, ExpiredCoalescing) {
    std::vector<stand_in_step> accesses = coalesced_start();
    accesses.push_back({.address = at(REG_BOOT_COUNT), .value = 0, .write = false});
    play(accesses);
    at_time(500, [](Stimulus& stimulus) { stimulus.expire_coalescing(kTransmit); });
    machine_->run_pass();
    const Entries entries = recording_.take();
    const std::ptrdiff_t access = position(entries, read(500, at(REG_BOOT_COUNT), 1));
    const std::ptrdiff_t notify = position(entries, about(500, Observed::notify, kTransmit));
    ASSERT_LT(std::max(access, notify), std::ssize(entries));
    EXPECT_EQ(notify < access, first());
}

/// TBL-02 is a part of the COMMIT, so nothing that after() does comes before it.
TEST_P(AccessOrder, NotificationAtCommit) {
    std::vector<stand_in_step> accesses = coalesced_start();
    accesses.push_back({.address = at(REG_TBL_CTL), .value = 1, .write = true});
    accesses.push_back({.address = at(REG_TBL_CTL), .value = 3, .write = true});
    accesses.push_back({.address = at(REG_TBL_CTL), .value = 2, .write = true});
    play(accesses);
    at_time(700, [](Stimulus& stimulus) { stimulus.raise_event(EVENT_MBOX); });
    machine_->run_pass();
    const Entries entries = recording_.take();
    const std::ptrdiff_t injected = position(entries, event(700, EVENT_MBOX));
    const std::ptrdiff_t notify = position(entries, about(700, Observed::notify, kTransmit));
    ASSERT_LT(std::max(injected, notify), std::ssize(entries));
    EXPECT_EQ(injected < notify, first());
}

}  // namespace
}  // namespace nic
