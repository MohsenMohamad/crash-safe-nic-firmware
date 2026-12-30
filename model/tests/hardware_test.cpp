// All state is in one object, and the record depends on the calls alone.

#include "model/hardware.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <vector>

#include "interface/registers.h"
#include "interface/settings.h"
#include "interface/testbench.hpp"
#include "model/tests/frames.hpp"
#include "model/tests/guest.hpp"
#include "model/tests/recording.hpp"
#include "model/tests/traffic.hpp"

namespace nic {
namespace {

class Nothing final : public Scheduler {
  public:
    void before(const Access& /*access*/, Stimulus& /*stimulus*/) noexcept override {}
    void after(const Access& /*access*/, Stimulus& /*stimulus*/) noexcept override {}
};

class Copy : public testing::Test {
  public:
    void access(Hardware& hardware, Access access) {
        while (!hardware.access(access, scheduler_, *unused_)) {
        }
    }

    Copy() { options_.time_us = 5; }

    /// Leaves everything in motion that can be.
    void first_part(Hardware& hardware) {
        access(hardware, {.address = at(REG_EV_PENDING), .value = 0xFF, .write = true});
        access(hardware, {.address = at(REG_QUEUE_PENDING), .value = 0x1D, .write = true});
        access(hardware, {.address = at(REG_TIMER_CMP), .value = 30'001, .write = true});
        access(hardware, {.address = at(REG_TIMER_ON), .value = 1, .write = true});
        access(hardware, {.address = at(REG_FW_STATE), .value = 1, .write = true});
        access(hardware, {.address = at(REG_FEAT_OFFER_LOW), .value = 0x15, .write = true});
        access(hardware, {.address = at(REG_FEAT_OFFER_HIGH), .value = 0x16, .write = true});
        access(hardware, {.address = at(REG_HOST_STATUS), .value = 1, .write = true});
        access(hardware, {.address = RETAINED_BASE + 0x1000, .value = 0x17, .write = true});
        hardware.lose_next(EVENT_LINK);
        hardware.lose_next(EVENT_TIMER);
        hardware.set_misuse(2);
        hardware.set_driver_ok(0x1800000019);
        hardware.set_link(true, 1'234'567);
        hardware.lose_next(EVENT_LINK);
        hardware.set_host_enable(3, true);
        hardware.hold_old_generation(true);
        hardware.hold_old_generation(false);
        // A second generation in use, and a transaction left open.
        access(hardware, {.address = at(REG_TBL_CTL), .value = 1, .write = true});
        access(hardware, {.address = setting(SET_PAIRS), .value = 2, .write = true});
        access(hardware, {.address = at(REG_TBL_CTL), .value = 2, .write = true});
        access(hardware, {.address = at(REG_TBL_CTL), .value = 1, .write = true});
        access(hardware, {.address = setting(SET_VLAN + 4), .value = 0x18, .write = true});
        hardware.post_command(std::vector<std::uint8_t>(7, 0x1A));
        // Frames in classification at the copy, and one that has not arrived.
        hardware.receive(frame_of(Ipv4{}), 10'000'000, 11'000'000);
        hardware.receive(to_address({0x02, 0x11, 0x22, 0x33, 0x44, 0x55}), 20'000'010, 40'000'000);
        hardware.receive(frame_of(Ipv6{}), 25'000'000, 1'000);
        hardware.lose_next(EVENT_TABLE);
        hardware.post_request(std::vector<std::uint8_t>(21));
        hardware.advance_to(20'000'050);
    }

    /// Leaves chains of every queue in flight, one that waits for tokens, a frame on the wire
    /// and one that is not yet classified.
    void start_queues(Hardware& hardware) {
        hardware.set_host_enable(3, false);
        hardware.set_memory(std::array{ram_.region()});
        const Frame bytes = joined(Frame(12), to_address(kFactoryMac, 1'518));
        const auto length = static_cast<std::uint32_t>(bytes.size());
        for (std::uint32_t queue = 0; queue < 5; ++queue) {
            DriverRing ring{ram_, GuestRam::BASE + (queue * DriverRing::BYTES), 8};
            const std::uint64_t place = GuestRam::BASE + 0x10000 + (std::uint64_t{queue} * 0x1000);
            ram_.write(place, bytes);
            const bool receives = queue == 0 || queue == 2;
            ring.describe(0, {.address = place,
                              .length = length,
                              .flags = receives ? kWrite : kNext,
                              .next = 1});
            ring.describe(1, {.address = place + 0x800, .length = 1, .flags = kWrite});
            for (int chain = 0; chain < 6; ++chain) {
                ring.offer(0);
            }
            hardware.set_ring(queue, ring.setup());
            hardware.set_host_enable(queue, true);
            access(hardware, {.address = queue_at(queue, REG_Q_RATE), .value = 900, .write = true});
            access(hardware, {.address = queue_at(queue, REG_Q_CMD), .value = 1, .write = true});
        }
        access(hardware, {.address = at(REG_CC_DONE), .value = 1, .write = true});
        hardware.receive(to_address(kFactoryMac), hardware.now_ns(), 0);
        hardware.receive(to_address(kFactoryMac), hardware.now_ns(), 500'000);
        // Queue 1 has a frame on the wire, and queue 3 one that is ready.
        hardware.advance_to(hardware.now_ns() + 900);
    }

    void second_part(Hardware& hardware) {
        for (std::uint32_t offset = 0; offset <= 0x53C; offset += 4) {
            access(hardware, {.address = at(offset)});
        }
        for (std::uint32_t offset = 0; offset < RETAINED_SIZE; offset += 4) {
            access(hardware, {.address = RETAINED_BASE + offset});
        }
        for (std::uint32_t offset = 0; offset < 0x490; offset += 4) {
            access(hardware, {.address = setting(offset)});
        }
        access(hardware, {.address = COMMAND_BASE + 4});
        access(hardware, {.address = at(REG_TBL_CTL), .value = 2, .write = true});
        access(hardware, {.address = setting(SET_VLAN + 4)});
        access(hardware, {.address = at(REG_CC_DONE), .value = 1, .write = true});
        hardware.receive(Frame(3), hardware.now_ns() + 7, 5);
        hardware.read_config();
        hardware.advance_to(hardware.now_ns() + 50'000'000);
        access(hardware, {.address = at(REG_TBL_OLDEST)});
        hardware.set_link(false, 0);
        hardware.set_link(true, 1);
        hardware.hold_old_generation(true);
        hardware.request_reset();
        hardware.advance_to(1'000'000'000);
        access(hardware, {.address = at(REG_BOOT_COUNT)});
        hardware.close();
    }

    void command_queue(Hardware& hardware, std::uint32_t queue, std::uint32_t code) {
        access(hardware, {.address = queue_at(queue, REG_Q_CMD), .value = code, .write = true});
    }

    /// Runs the second part with the original and with a copy, and returns what both record.
    Entries continue_twice(Hardware& original) {
        // The memory is the host's, so each run needs the same bytes.
        const std::vector<std::uint8_t> memory = ram_.read(GuestRam::BASE, GuestRam::SIZE);
        const std::uint64_t number = recording_.next_number();
        Hardware copy = original;

        second_part(original);
        const Entries expected = recording_.take();
        const std::vector<std::uint8_t> result = ram_.read(GuestRam::BASE, GuestRam::SIZE);

        ram_.write(GuestRam::BASE, memory);
        recording_.restart(number, copy.now_ns());
        second_part(copy);
        EXPECT_EQ(recording_.take(), expected);
        EXPECT_EQ(ram_.read(GuestRam::BASE, GuestRam::SIZE), result);
        return expected;
    }

    GuestRam ram_;
    Latencies latencies_;  // Never changes during a run, so both can ask it.
    Recording recording_;
    Recording other_recording_;
    Nothing scheduler_;
    std::unique_ptr<Device> unused_ = make_device(Profile::small, {}, other_recording_);
    PowerOn options_ = with_seed(99);
};

TEST_F(Copy, ContinuesLikeTheOriginal) {
    Hardware original{Profile::small, options_, recording_};
    first_part(original);
    const std::uint64_t number = recording_.next_number();
    Hardware copy = original;

    static_cast<void>(recording_.take());
    second_part(original);
    const Entries expected = recording_.take();
    EXPECT_GT(expected.size(), 2'000);
    EXPECT_EQ(expected.back().kind, Observed::closed);

    recording_.restart(number, copy.now_ns());
    second_part(copy);
    EXPECT_EQ(recording_.take(), expected);
}

TEST_F(Copy, ContinuesWithChainsInFlight) {
    PowerOn options = options_;
    options.timing = &latencies_;
    latencies_.set(3, DmaStep::data, 50'000);
    Hardware original{Profile::small, options, recording_};
    first_part(original);
    start_queues(original);
    EXPECT_FALSE(has_fault(recording_.take()));
    const Entries entries = continue_twice(original);
    for (const Observed kind : {Observed::frame_sent, Observed::fetch, Observed::notify}) {
        EXPECT_GT(std::ranges::count(entries, kind, &Entry::kind), 3) << name(kind);
    }
}

/// A queue in each state, a frame on the wire without its chain, and a fenced operation.
TEST_F(Copy, ContinuesWithChainsThatAreGivenUp) {
    PowerOn options = options_;
    options.timing = &latencies_;
    latencies_.set(5, DmaStep::data, 50'000);
    latencies_.set(3, DmaStep::data, 50'000);
    Hardware original{Profile::small, options, recording_};
    first_part(original);
    start_queues(original);
    command_queue(original, 0, kAbort);
    command_queue(original, 1, kAbort);
    command_queue(original, 1, kForce);
    command_queue(original, 3, kAbort);
    command_queue(original, 3, kForce);
    command_queue(original, 3, kResume);
    command_queue(original, 4, kStop);
    EXPECT_FALSE(has_fault(recording_.take()));
    const Entries entries = continue_twice(original);
    for (const Observed kind : {Observed::frame_sent, Observed::fetch, Observed::discard}) {
        EXPECT_GT(std::ranges::count(entries, kind, &Entry::kind), 0) << name(kind);
    }
    EXPECT_GT(std::ranges::count_if(entries,
                                    [](const Entry& entry) {
                                        return entry.kind == Observed::dma_end &&
                                               (entry.value & NO_EFFECT) != 0;
                                    }),
              0);
}

TEST_F(Copy, SameCallsGiveTheSameRecord) {
    std::array<Entries, 2> records;
    for (Entries& record : records) {
        recording_.restart();
        Hardware hardware{Profile::small, options_, recording_};
        first_part(hardware);
        second_part(hardware);
        record = recording_.take();
    }
    EXPECT_EQ(records[0], records[1]);
}

}  // namespace
}  // namespace nic
