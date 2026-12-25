// All state is in one object, and the record depends on the calls alone.

#include "model/hardware.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

#include "interface/registers.h"
#include "interface/settings.h"
#include "interface/testbench.hpp"
#include "model/tests/frames.hpp"
#include "model/tests/recording.hpp"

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

    void second_part(Hardware& hardware) {
        for (std::uint32_t offset = 0; offset <= 0x340; offset += 4) {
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
