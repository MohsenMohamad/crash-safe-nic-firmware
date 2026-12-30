// HIF-04: when the driver is told about a change of the shown link state.

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>

#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"
#include "model/tests/recording.hpp"

namespace nic {
namespace {

class LinkNotice : public testing::TestWithParam<Profile> {
  public:
    LinkNotice() { static_cast<void>(recording_.take()); }

    void show(std::uint32_t status) const { device_->write(at(REG_HOST_STATUS), status); }
    void finish_reset() const { device_->write(at(REG_RESET_DONE), 1); }
    [[nodiscard]] static Entry notice(std::uint64_t time_ns) {
        return mark(time_ns, Observed::config_notify);
    }
    /// Since the last call.
    [[nodiscard]] std::uint32_t notices() {
        std::uint32_t count = 0;
        for (const Entry& entry : recording_.take()) {
            count += entry.kind == Observed::config_notify ? 1 : 0;
        }
        return count;
    }

    Recording recording_;
    std::unique_ptr<Device> device_ = make_device(GetParam(), {}, recording_);
};

INSTANTIATE_TEST_SUITE_P(Device, LinkNotice, testing::Values(Profile::primary, Profile::small),
                         [](const testing::TestParamInfo<Profile>& profile) {
                             return profile.param == Profile::primary ? "primary" : "small";
                         });

TEST_P(LinkNotice, EachChangeWithADriver) {
    device_->set_driver_ok(0);
    static_cast<void>(recording_.take());
    show(1);
    EXPECT_EQ(recording_.take(), (Entries{write(0, at(REG_HOST_STATUS), 1), notice(0)}));
    show(1);
    show(0xFFFFFFFF);  // The other bits are reserved.
    EXPECT_EQ(notices(), 0);
    show(0xFFFFFFFE);
    show(1);
    EXPECT_EQ(notices(), 2);
}

/// No driver has read `status` yet.
TEST_P(LinkNotice, NoneBeforeTheFirstReset) {
    show(1);
    device_->request_reset();
    finish_reset();
    device_->set_driver_ok(0);
    EXPECT_EQ(notices(), 0);
}

TEST_P(LinkNotice, NoneWithoutAnyReset) {
    show(1);
    device_->set_driver_ok(0);
    EXPECT_EQ(notices(), 0);
}

/// Also between RESET_DONE and DRIVER_OK, and also if the change is taken back.
TEST_P(LinkNotice, OneForAllChangesDuringAReset) {
    device_->set_driver_ok(0);
    for (const std::uint32_t during : {0U, 1U, 2U, 3U}) {
        for (const std::uint32_t behind : {0U, 1U, 2U}) {
            device_->request_reset();
            for (std::uint32_t change = 0; change < during; ++change) {
                show(1 - device_->peek(REG_HOST_STATUS));
            }
            finish_reset();
            for (std::uint32_t change = 0; change < behind; ++change) {
                show(1 - device_->peek(REG_HOST_STATUS));
            }
            EXPECT_EQ(notices(), 0);
            const std::uint64_t time = device_->now_ns();
            device_->write(at(REG_EV_PENDING), 0xFFFFFFFF);
            static_cast<void>(recording_.take());
            device_->set_driver_ok(0);
            Entries expected{level(time + 100, at(REG_HOST_STATE), 2),
                             event(time + 100, EVENT_HOST)};
            if (during + behind != 0) {
                expected.push_back(notice(time + 100));
            }
            EXPECT_EQ(recording_.take(), expected) << during << ' ' << behind;
        }
    }
}

/// A request that comes while one is open is no new one, and changes nothing.
TEST_P(LinkNotice, OnlyTheLastResetCounts) {
    device_->request_reset();
    show(1);
    finish_reset();
    device_->request_reset();
    finish_reset();
    device_->set_driver_ok(0);
    EXPECT_EQ(notices(), 0);

    device_->request_reset();
    show(0);
    device_->request_reset();
    finish_reset();
    device_->set_driver_ok(0);
    EXPECT_EQ(notices(), 1);
}

/// The device sends it, so the firmware may have started again in between.
TEST_P(LinkNotice, NoticeSurvivesACpuRestart) {
    device_->request_reset();
    show(1);
    device_->restart_cpu(2);
    show(1);
    finish_reset();
    device_->set_driver_ok(0);
    EXPECT_EQ(notices(), 1);
}

}  // namespace
}  // namespace nic
