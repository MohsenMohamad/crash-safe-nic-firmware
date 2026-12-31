// Notifications of used chains: COA-01 to COA-05, TBL-02 and the injected timer.

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <initializer_list>
#include <vector>

#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/settings.h"
#include "interface/testbench.hpp"
#include "model/tests/frames.hpp"
#include "model/tests/guest.hpp"
#include "model/tests/recording.hpp"
#include "model/tests/traffic.hpp"

namespace nic {
namespace {

constexpr std::uint32_t kBegin = 1;
constexpr std::uint32_t kCommit = 2;
constexpr std::uint32_t kLargest = 1'518;

using Times = std::vector<std::uint64_t>;

/// The two values of a queue.
struct Limits {
    std::uint32_t max_packets = 0;
    std::uint32_t max_usecs = 0;
};

/// Most tests use received frames: the chain of a frame that arrives at t is used at t + 2,000,
/// after its data and its index.
struct Coalesced : Traffic {
    using Traffic::Traffic;

    /// Opens a transaction with these values.
    void edit(std::uint32_t queue, const Limits& limits) const {
        device->write(at(REG_TBL_CTL), kBegin);
        const std::uint32_t own = setting(SET_COALESCING + (queue * SET_COALESCING_STRIDE));
        device->write(own + SET_MAX_PACKETS, limits.max_packets);
        device->write(own + SET_MAX_USECS, limits.max_usecs);
    }
    /// Returns the time of the COMMIT.
    // NOLINTNEXTLINE(modernize-use-nodiscard): many tests do not need it.
    std::uint64_t commit() const {
        const std::uint64_t time = now();
        device->write(at(REG_TBL_CTL), kCommit);
        return time;
    }
    // NOLINTNEXTLINE(modernize-use-nodiscard): the same.
    std::uint64_t set(std::uint32_t queue, const Limits& limits) const {
        edit(queue, limits);
        return commit();
    }

    /// Starts queue 0 with these values and a full ring. Returns a time for the first chain.
    std::uint64_t receive_with(const Limits& limits) {
        set(0, limits);
        for (std::uint32_t buffer = 0; buffer < RING; ++buffer) {
            offer_writable(0, 100);
        }
        start(0);
        static_cast<void>(recording.take());
        return now() + 5'000;
    }
    /// Lets queue 0 use a chain at each of these times.
    void use_at(std::initializer_list<std::uint64_t> times) const {
        for (const std::uint64_t time : times) {
            static_cast<void>(device->receive(to_address(kFactoryMac), time - 2'000, 0));
        }
    }

    /// The used indices and what follows from them, since the last call.
    Entries used_and_notified() {
        return take(
            {Observed::used_index, Observed::available_flags, Observed::notify, Observed::fault});
    }
    /// The times of the notifications of a queue since the last call.
    Times notified(std::uint32_t queue = 0) {
        Times times;
        for (const Entry& entry : take({Observed::notify})) {
            if (entry.address == queue) {
                times.push_back(entry.time_ns);
            }
        }
        return times;
    }
};

Entry flags(std::uint64_t time, std::uint32_t queue, std::uint32_t value = 0) {
    return about(time, Observed::available_flags, queue, value);
}
Entry notify(std::uint64_t time, std::uint32_t queue) {
    return about(time, Observed::notify, queue);
}
Entry used(std::uint64_t time, std::uint32_t queue, std::uint32_t index, std::uint64_t chain) {
    return about(time, Observed::used_index, queue, index, chain);
}

class Coalescing : public testing::TestWithParam<Profile> {
  public:
    Coalesced t{GetParam()};
};

INSTANTIATE_TEST_SUITE_P(Notifications, Coalescing,
                         testing::Values(Profile::primary, Profile::small), profile_name);

/// COA-01, and a number of 1, which means the same.
TEST_P(Coalescing, EveryChain) {
    for (const Limits& limits :
         {Limits{.max_packets = 0, .max_usecs = 0}, Limits{.max_packets = 0, .max_usecs = 40},
          Limits{.max_packets = 5, .max_usecs = 0}, Limits{.max_packets = 1, .max_usecs = 40}}) {
        Coalesced own{GetParam()};
        const std::uint64_t time = own.receive_with(limits);
        own.use_at({time, time + 700});
        own.run(200'000);
        EXPECT_EQ(own.used_and_notified(),
                  (Entries{used(time, 0, 1, 0), flags(time, 0), notify(time, 0),
                           used(time + 700, 0, 2, 1), flags(time + 700, 0), notify(time + 700, 0)}))
            << limits.max_packets << " " << limits.max_usecs;
    }
}

/// Also for two chains that are used at the same time, in RUN and in ERROR.
TEST_P(Coalescing, EveryChainOfOneTime) {
    for (const Limits& limits :
         {Limits{.max_packets = 0, .max_usecs = 40}, Limits{.max_packets = 5, .max_usecs = 0}}) {
        for (const bool fails : {false, true}) {
            Coalesced own{GetParam()};
            const std::uint64_t time = own.receive_with(limits);
            own.latencies.set(0, DmaStep::index, 6'000);
            own.use_at({time, time + 1'000});
            own.run_through(time);
            if (fails) {
                own.rings.at(0).publish(99);  // RNG-10 for the next frame.
                own.use_at({time + 3'000});
            }
            own.run(200'000);
            EXPECT_EQ(own.state(0), fails ? kError : kRun);
            EXPECT_EQ(own.notified(), (Times{time + 5'000, time + 5'000}));
        }
    }
}

/// COA-02 by the number. Two of three are not enough, and the next three count anew.
TEST_P(Coalescing, EnoughChains) {
    const std::uint64_t time = t.receive_with({.max_packets = 3, .max_usecs = 1'000});
    t.use_at({time, time + 10'000, time + 20'000, time + 30'000, time + 40'000, time + 50'000});
    t.run_through(time + 60'000);
    EXPECT_EQ(
        t.used_and_notified(),
        (Entries{used(time, 0, 1, 0), used(time + 10'000, 0, 2, 1), used(time + 20'000, 0, 3, 2),
                 flags(time + 20'000, 0), notify(time + 20'000, 0), used(time + 30'000, 0, 4, 3),
                 used(time + 40'000, 0, 5, 4), used(time + 50'000, 0, 6, 5),
                 flags(time + 50'000, 0), notify(time + 50'000, 0)}));
    t.run(2'000'000);
    EXPECT_EQ(t.notified(), Times{});  // The timer has stopped.
}

/// COA-02 by the time, which begins with the first unreported chain.
TEST_P(Coalescing, TimeOfTheFirstChain) {
    const std::uint64_t time = t.receive_with({.max_packets = 8, .max_usecs = 50});
    t.use_at({time, time + 30'000, time + 50'001});
    t.device->run_until(time + 50'000);
    EXPECT_EQ(t.notified(), Times{});
    t.run_through(time + 50'000);
    EXPECT_EQ(t.notified(), Times{time + 50'000});
    t.run(300'000);
    EXPECT_EQ(t.notified(), Times{time + 100'001});
}

/// Two chains that are used when the timer is due count first.
TEST_P(Coalescing, ChainsAtTheTimeOfTheTimer) {
    const std::uint64_t time = t.receive_with({.max_packets = 8, .max_usecs = 50});
    t.latencies.set(1, DmaStep::index, 11'000);
    t.use_at({time, time + 40'000, time + 45'000});
    t.run(300'000);
    EXPECT_EQ(t.used_and_notified(), (Entries{used(time, 0, 1, 0), used(time + 50'000, 0, 2, 1),
                                              used(time + 50'000, 0, 3, 2), flags(time + 50'000, 0),
                                              notify(time + 50'000, 0)}));
}

/// The number is reached when the timer is due. Only one of them notifies.
TEST_P(Coalescing, NumberAtTheTimeOfTheTimer) {
    const std::uint64_t time = t.receive_with({.max_packets = 2, .max_usecs = 50});
    t.use_at({time, time + 50'000});
    t.run(300'000);
    EXPECT_EQ(t.notified(), Times{time + 50'000});
}

/// 4,294.967295 s, which does not wrap.
TEST_P(Coalescing, LargestValues) {
    const std::uint64_t time = t.receive_with({.max_packets = 0xFFFFFFFF, .max_usecs = 0xFFFFFFFF});
    t.use_at({time, time + 1'000});
    t.device->run_until(time + 4'294'967'295'000);
    EXPECT_EQ(t.notified(), Times{});
    t.run(1);
    EXPECT_EQ(t.notified(), Times{time + 4'294'967'295'000});
}

/// RNG-03: the flags count when the notification is due, and it is not made up for.
TEST_P(Coalescing, WithheldNotification) {
    const std::uint64_t time = t.receive_with({.max_packets = 2, .max_usecs = 50});
    t.rings.at(0).suppress_notifications(true);
    t.use_at({time, time + 1'000, time + 5'000});
    t.run_through(time + 1'000);
    t.rings.at(0).suppress_notifications(false);
    t.run(300'000);
    EXPECT_EQ(
        t.used_and_notified(),
        (Entries{used(time, 0, 1, 0), used(time + 1'000, 0, 2, 1), flags(time + 1'000, 0, 1),
                 used(time + 5'000, 0, 3, 2), flags(time + 55'000, 0), notify(time + 55'000, 0)}));
}

/// Every queue has its own values, and the control queue has none.
TEST_P(Coalescing, EachQueueItsOwn) {
    const std::uint32_t last = t.control() - 1;
    for (std::uint32_t queue = 0; queue < t.control(); ++queue) {
        t.set(queue, {.max_packets = 9, .max_usecs = 700});
    }
    t.set(1, {.max_packets = 2, .max_usecs = 700});
    t.set(last, {.max_packets = 9, .max_usecs = 60});
    for (const std::uint32_t queue : {1U, last}) {
        t.offer_frame(queue, to_address(kFactoryMac, kLargest));
        t.offer_frame(queue, to_address(kFactoryMac, kLargest));
    }
    t.offer_command(std::array<std::uint8_t, 3>{1, 1, 0});
    const std::uint64_t first = t.start(1);
    t.run(200'000);  // Longer than the frames of queue 1 take.
    const std::uint64_t second = t.start(last);
    t.run(200'000);
    const std::uint64_t command = t.start(t.control());
    t.run(5'000);
    const std::uint64_t done = t.now();
    t.device->write(at(REG_CC_DONE), 1);
    t.run(5'000);
    EXPECT_LT(command, done);
    // Data, the frames on the wire one behind the other, and the index.
    const std::uint64_t used_first = 2'000 + t.wire_ns(kLargest);
    const std::uint64_t used_second = used_first + t.wire_ns(kLargest);
    EXPECT_EQ(t.take({Observed::notify}),
              (Entries{notify(first + used_second, 1), notify(second + used_first + 60'000, last),
                       notify(done + 2'000, t.control())}));
}

/// COA-03 and TBL-02 by the number: three chains wait at the COMMIT.
TEST_P(Coalescing, CommitWithWaitingChains) {
    struct Case {
        Limits limits;
        bool at_once = false;
    };
    for (const auto& [limits, at_once] :
         {Case{.limits = {.max_packets = 2, .max_usecs = 900}, .at_once = true},
          Case{.limits = {.max_packets = 3, .max_usecs = 900}, .at_once = true},
          Case{.limits = {.max_packets = 4, .max_usecs = 900}, .at_once = false},
          Case{.limits = {.max_packets = 0, .max_usecs = 900}, .at_once = true},
          Case{.limits = {.max_packets = 9, .max_usecs = 0}, .at_once = true}}) {
        Coalesced own{GetParam()};
        const std::uint64_t time = own.receive_with({.max_packets = 9, .max_usecs = 1'000});
        own.use_at({time, time + 1'000, time + 2'000});
        own.run_through(time + 10'000);
        own.edit(0, limits);
        EXPECT_EQ(own.notified(), Times{});  // The shadow does not count.
        const std::uint64_t commit = own.commit();
        EXPECT_EQ(own.notified(), at_once ? Times{commit} : Times{}) << limits.max_packets;
        // Either way the next chain meets the new values.
        const std::uint64_t next = own.now() + 5'000;
        own.use_at({next});
        own.run_through(next);
        const bool each = limits.max_packets == 0 || limits.max_usecs == 0;
        EXPECT_EQ(own.notified(), at_once && !each ? Times{} : Times{next}) << limits.max_packets;
    }
}

/// COA-03 by the time, with a new time that is over, is over now, and is 1 ns away.
TEST_P(Coalescing, CommitWithAnotherTime) {
    struct Case {
        std::uint64_t waited_ns;  ///< Before the COMMIT.
        std::uint64_t notified_ns;
    };
    for (const auto& [waited_ns, notified_ns] :
         {Case{.waited_ns = 70'000, .notified_ns = 70'000},
          Case{.waited_ns = 60'000, .notified_ns = 60'000},
          Case{.waited_ns = 59'999, .notified_ns = 60'000},
          Case{.waited_ns = 10'000, .notified_ns = 60'000}}) {
        Coalesced own{GetParam()};
        const std::uint64_t time = own.receive_with({.max_packets = 9, .max_usecs = 1'000});
        own.use_at({time});
        own.device->run_until(time + waited_ns - 300);
        EXPECT_EQ(own.set(0, {.max_packets = 9, .max_usecs = 60}), time + waited_ns);
        own.run(200'000);
        EXPECT_EQ(own.notified(), Times{time + notified_ns});
    }
    // A longer time counts as well.
    const std::uint64_t time = t.receive_with({.max_packets = 9, .max_usecs = 50});
    t.use_at({time});
    t.run_through(time);
    t.set(0, {.max_packets = 9, .max_usecs = 80});
    t.run(200'000);
    EXPECT_EQ(t.notified(), Times{time + 80'000});
}

/// A transaction that a CPU restart discards changes nothing, and the restart neither.
TEST_P(Coalescing, RestartOfTheCpu) {
    const std::uint64_t time = t.receive_with({.max_packets = 9, .max_usecs = 50});
    t.use_at({time});
    t.run_through(time);
    t.edit(0, {.max_packets = 1, .max_usecs = 1});
    t.device->restart_cpu(2);
    t.run(200'000);
    EXPECT_EQ(t.notified(), Times{time + 50'000});
}

/// COA-05 and R5 with nothing in flight: STOPPING or ABORTING, the notification, HALTED.
TEST_P(Coalescing, StopBeforeTheTimer) {
    for (const std::uint32_t code : {kStop, kAbort}) {
        Coalesced own{GetParam()};
        const std::uint64_t time = own.receive_with({.max_packets = 9, .max_usecs = 50});
        own.use_at({time, time + 1'000});
        own.device->run_until(time + 49'900);
        static_cast<void>(own.recording.take());
        const std::uint64_t stop = own.command(0, code);
        own.run(200'000);
        EXPECT_EQ(own.recording.take(),
                  (Entries{write(stop, queue_at(0, REG_Q_CMD), code), queue_event(stop, 0),
                           flags(stop, 0), notify(stop, 0),
                           level(stop, queue_at(0, REG_Q_STATE), kHalted), queue_event(stop, 0)}));
    }
}

/// R5 the other way round. HALTED notifies again only for a chain that was used in between.
TEST_P(Coalescing, TimerBeforeTheStop) {
    for (const bool between : {false, true}) {
        Coalesced own{GetParam()};
        const std::uint64_t time = own.receive_with({.max_packets = 9, .max_usecs = 50});
        own.use_at({time});
        if (between) {
            own.use_at({time + 50'500});
        }
        own.run_through(time + 51'000);
        EXPECT_EQ(own.notified(), Times{time + 50'000});
        const std::uint64_t stop = own.command(0, kStop);
        own.run(200'000);
        EXPECT_EQ(own.notified(), between ? Times{stop} : Times{});
    }
}

/// STOPPING takes longer than the timer and reaches the number. COMMIT asks for each chain.
TEST_P(Coalescing, NothingWhileTheQueueStops) {
    for (const std::uint32_t code : {kStop, kAbort}) {
        Coalesced own{GetParam()};
        const std::uint64_t time = own.receive_with({.max_packets = 2, .max_usecs = 50});
        own.latencies.set(1, DmaStep::data, 100'000);
        own.use_at({time, time + 1'000});
        own.run_through(time);
        own.command(0, code);
        EXPECT_EQ(own.state(0), code == kStop ? kStopping : kAborting);
        own.device->expire_coalescing(0);
        own.set(0, {});
        own.run(200'000);
        EXPECT_EQ(own.state(0), kHalted);
        // The data ends 100,000 after the arrival. ABORT then discards the chain.
        const std::uint64_t end = time - 1'000 + 100'000 + (code == kStop ? 1'000 : 0);
        EXPECT_EQ(own.notified(), Times{end});
        EXPECT_EQ(own.rings.at(0).used_index(), code == kStop ? 2 : 1);
    }
}

/// FORCE is a way to HALTED too.
TEST_P(Coalescing, ForceReportsWaitingChains) {
    const std::uint64_t time = t.receive_with({.max_packets = 9, .max_usecs = 50});
    t.latencies.set(1, DmaStep::data, kStuck);
    t.use_at({time, time + 1'000});
    t.run_through(time);
    t.command(0, kAbort);
    EXPECT_EQ(t.notified(), Times{});
    const std::uint64_t force = t.command(0, kForce);
    t.run(200'000);
    EXPECT_EQ(t.notified(), Times{force});
}

/// Until ABORT a reset changes nothing. HALTED sends nothing then, and START begins with 0.
TEST_P(Coalescing, Reset) {
    const std::uint64_t time = t.receive_with({.max_packets = 2, .max_usecs = 50});
    t.use_at({time});
    t.run_through(time);
    t.device->request_reset();
    t.run(100'000);
    EXPECT_EQ(t.notified(), Times{time + 50'000});

    Coalesced own{GetParam()};
    const std::uint64_t waiting = own.receive_with({.max_packets = 2, .max_usecs = 50});
    own.use_at({waiting});
    own.run_through(waiting);
    own.device->request_reset();
    own.command(0, kAbort);
    own.command(0, kRelease);
    own.device->write(at(REG_RESET_DONE), 1);
    own.device->set_driver_ok(0);
    own.start(0);  // The ring still has its buffers.
    EXPECT_EQ(own.take({Observed::available_flags}), Entries{});
    const std::uint64_t next = own.now() + 5'000;
    own.use_at({next});
    own.run(200'000);
    EXPECT_EQ(own.notified(), Times{next + 50'000});
}

/// ERROR is as RUN: the timer goes on, and the number counts for what is still in flight.
TEST_P(Coalescing, QueueInError) {
    for (const std::uint32_t max_packets : {2U, 3U}) {
        Coalesced own{GetParam()};
        const std::uint64_t time = own.receive_with({.max_packets = max_packets, .max_usecs = 50});
        own.latencies.set(1, DmaStep::data, 20'000);
        own.use_at({time, time + 1'000});
        own.run_through(time);
        own.rings.at(0).publish(99);  // RNG-10 for the next frame.
        own.use_at({time + 3'000});
        own.run(5'000);
        EXPECT_EQ(own.state(0), kError);
        own.run(200'000);
        // The data ends 20,000 after the arrival, and the index 1,000 later.
        EXPECT_EQ(own.notified(), Times{time + (max_packets == 2 ? 20'000 : 50'000)});
    }
}

/// The injected timer. A chain that is used now counts first, and a second call adds nothing.
TEST_P(Coalescing, ExpiredTimer) {
    const std::uint64_t time = t.receive_with({.max_packets = 9, .max_usecs = 50});
    t.device->expire_coalescing(0);  // Nothing waits.
    t.use_at({time, time + 10'000, time + 20'000});
    t.device->run_until(time + 10'000);
    t.device->expire_coalescing(0);
    t.device->expire_coalescing(0);
    t.run(300'000);
    EXPECT_EQ(t.used_and_notified(),
              (Entries{used(time, 0, 1, 0), used(time + 10'000, 0, 2, 1), flags(time + 10'000, 0),
                       notify(time + 10'000, 0), used(time + 20'000, 0, 3, 2),
                       flags(time + 70'000, 0), notify(time + 70'000, 0)}));
    for (std::uint32_t queue = 0; queue < t.queues(); ++queue) {
        t.device->expire_coalescing(queue);
    }
    t.run(1'000);
    EXPECT_EQ(t.used_and_notified(), Entries{});
    t.device->expire_coalescing(t.queues());
    EXPECT_TRUE(has_fault(t.recording.take()));
}

/// The number is reached at the time of the injected timer.
TEST_P(Coalescing, ExpiredTimerAndNumber) {
    const std::uint64_t time = t.receive_with({.max_packets = 2, .max_usecs = 50});
    t.use_at({time, time + 10'000, time + 20'000});
    t.device->run_until(time + 10'000);
    t.device->expire_coalescing(0);
    t.run(300'000);
    EXPECT_EQ(t.notified(), (Times{time + 10'000, time + 70'000}));
}

/// VHU-10: the memory of the last chain may be gone, so the flags are those of the present one.
TEST_P(Coalescing, FlagsInThePresentMemory) {
    GuestRam other;
    DriverRing ring{other, GuestRam::BASE, Traffic::RING};
    ring.suppress_notifications(true);
    const std::uint64_t time = t.receive_with({.max_packets = 9, .max_usecs = 50});
    t.use_at({time});
    t.run_through(time);
    static_cast<void>(t.recording.take());
    t.device->set_memory(std::array{other.region()});
    t.run(200'000);
    EXPECT_EQ(t.used_and_notified(), Entries{flags(time + 50'000, 0, 1)});
}

/// A chain that ends or is discarded still has its own memory.
TEST_P(Coalescing, FlagsInTheMemoryOfTheChain) {
    GuestRam other;
    DriverRing ring{other, GuestRam::BASE, Traffic::RING};
    ring.suppress_notifications(true);
    for (const std::uint32_t code : {kStartCommand, kStop, kAbort, kForce}) {
        Coalesced own{GetParam()};
        const std::uint64_t time = own.receive_with({.max_packets = 2, .max_usecs = 50});
        own.latencies.set(1, DmaStep::data, 20'000);
        own.use_at({time, time + 1'000});
        own.run_through(time);
        own.device->set_memory(std::array{other.region()});
        if (code != kStartCommand) {
            own.command(0, code == kForce ? kAbort : code);
        }
        if (code == kForce) {
            own.command(0, kForce);
        }
        own.run(30'000);
        EXPECT_EQ(own.notified().size(), 1) << code;
    }
}

/// The host has taken the memory of the ring away. Nothing is read, and nothing waits then.
TEST_P(Coalescing, RingWithoutMemory) {
    const std::uint64_t time = t.receive_with({.max_packets = 9, .max_usecs = 50});
    t.use_at({time});
    t.run_through(time);
    static_cast<void>(t.recording.take());
    GuestRam other{0x900000};
    t.device->set_memory(std::array{other.region()});
    t.run(200'000);
    EXPECT_EQ(t.used_and_notified(), Entries{fault(time + 50'000)});
    t.command(0, kStop);
    EXPECT_EQ(t.used_and_notified(), Entries{});
}

}  // namespace
}  // namespace nic
