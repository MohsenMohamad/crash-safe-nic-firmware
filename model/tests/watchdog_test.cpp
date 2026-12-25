// The watchdog, SW_RESTART and PANIC of a device whose CPU is the test.

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>

#include "interface/registers.h"
#include "interface/testbench.hpp"
#include "model/tests/recording.hpp"

namespace nic {
namespace {

constexpr std::uint64_t kPeriod = 100'000'000;

class Watchdog : public testing::Test {
  public:
    Watchdog() { static_cast<void>(recording_.take()); }

    Recording recording_;
    std::unique_ptr<Device> device_ = make_device(Profile::small, {}, recording_);
};

TEST_F(Watchdog, ExpiresAgainAndAgain) {
    device_->run_until(kPeriod);
    EXPECT_EQ(recording_.take(), Entries{});
    device_->run_until((3 * kPeriod) + 1);
    EXPECT_EQ(recording_.take(), (Entries{cpu_start(kPeriod, 1), cpu_start(2 * kPeriod, 1),
                                          cpu_start(3 * kPeriod, 1)}));
    EXPECT_EQ(device_->read(at(REG_BOOT_COUNT)), 4);
    EXPECT_EQ(device_->read(at(REG_START_CAUSE)), 1);
}

TEST_F(Watchdog, FeedOneAccessBeforeTheExpiry) {
    device_->run_until(kPeriod - 100);
    device_->write(at(REG_WDOG_FEED), 0);  // Any value feeds.
    EXPECT_EQ(device_->read(at(REG_BOOT_COUNT)), 1);
    static_cast<void>(recording_.take());
    device_->run_until((2 * kPeriod) - 100);
    EXPECT_EQ(recording_.take(), Entries{});
    device_->run_until(2 * kPeriod);
    EXPECT_EQ(recording_.take(), Entries{cpu_start((2 * kPeriod) - 100, 1)});
}

TEST_F(Watchdog, FeedAtTheExpiryIsTooLate) {
    device_->run_until(kPeriod);
    device_->write(at(REG_WDOG_FEED), 0xFFFFFFFF);
    EXPECT_EQ(recording_.take(),
              (Entries{cpu_start(kPeriod, 1), write(kPeriod, at(REG_WDOG_FEED), 0xFFFFFFFF)}));
}

TEST_F(Watchdog, ExpiresWithinTheTimeOfAnAccess) {
    device_->run_until(kPeriod - 30);
    EXPECT_EQ(device_->read(at(REG_BOOT_COUNT)), 1);
    EXPECT_EQ(device_->read(at(REG_BOOT_COUNT)), 2);
    EXPECT_EQ(recording_.take(),
              (Entries{read(kPeriod - 30, at(REG_BOOT_COUNT), 1), cpu_start(kPeriod, 1),
                       read(kPeriod + 70, at(REG_BOOT_COUNT), 2)}));
}

TEST_F(Watchdog, ComesAfterTheHostAtTheSameTime) {
    device_->write(at(REG_EV_PENDING), 0xFF);
    device_->run_until(kPeriod);
    static_cast<void>(recording_.take());
    device_->set_link(false, 0);
    device_->restart_cpu(3);  // The restart feeds the watchdog before it expires.
    device_->run_until(kPeriod + 1);
    EXPECT_EQ(recording_.take(), (Entries{level(kPeriod, at(REG_LINK_STATE), 0),
                                          event(kPeriod, EVENT_LINK), cpu_start(kPeriod, 3)}));
}

TEST_F(Watchdog, ComesAfterTheTimerAtTheSameTime) {
    device_->write(at(REG_TIMER_CMP), 100'000);
    device_->write(at(REG_TIMER_ON), 1);
    static_cast<void>(recording_.take());
    device_->run_until(kPeriod + 1);
    EXPECT_EQ(recording_.take(), (Entries{level(kPeriod, at(REG_TIMER_ON), 0),
                                          event(kPeriod, EVENT_TIMER), cpu_start(kPeriod, 1)}));
    EXPECT_EQ(device_->read(at(REG_EV_PENDING)), 0xDF);
}

TEST_F(Watchdog, EveryCpuStartRestartsIt) {
    device_->run_until(kPeriod / 2);
    device_->restart_cpu(2);
    device_->run_until(kPeriod + 1);
    static_cast<void>(recording_.take());
    device_->run_until((kPeriod / 2) + kPeriod + 1);
    EXPECT_EQ(recording_.take(), Entries{cpu_start((kPeriod / 2) + kPeriod, 1)});
}

TEST_F(Watchdog, SoftwareRestartNeedsItsKey) {
    device_->write(at(REG_SW_RESTART), 0x52535431);
    device_->write(at(REG_SW_RESTART), 0x52535430);
    EXPECT_EQ(recording_.take(),
              (Entries{write(0, at(REG_SW_RESTART), 0x52535431),
                       write(100, at(REG_SW_RESTART), 0x52535430), cpu_start(100, 2)}));
    EXPECT_EQ(device_->now_ns(), 200);
    EXPECT_EQ(device_->read(at(REG_START_CAUSE)), 2);
}

TEST_F(Watchdog, AnyPanicWriteRestarts) {
    device_->write(at(REG_PANIC), 0);
    EXPECT_EQ(recording_.take(), (Entries{write(0, at(REG_PANIC), 0), cpu_start(0, 3)}));
    EXPECT_EQ(device_->read(at(REG_START_CAUSE)), 3);
    EXPECT_EQ(device_->read(at(REG_BOOT_COUNT)), 2);
}

}  // namespace
}  // namespace nic
