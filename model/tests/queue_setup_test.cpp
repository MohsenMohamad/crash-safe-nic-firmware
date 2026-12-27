// Guest memory and rings as the host gives them to the device.

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <vector>

#include "interface/registers.h"
#include "interface/testbench.hpp"
#include "model/tests/guest.hpp"
#include "model/tests/recording.hpp"

namespace nic {
namespace {

class QueueSetup : public testing::TestWithParam<Profile> {
  public:
    QueueSetup() {
        device_->set_memory(std::array{ram_.region()});
        static_cast<void>(recording_.take());
    }

    [[nodiscard]] static std::uint32_t queues() { return GetParam() == Profile::primary ? 9 : 5; }
    [[nodiscard]] static std::uint16_t entries() {
        return GetParam() == Profile::primary ? 256 : 8;
    }
    [[nodiscard]] static RingSetup ring() {
        constexpr std::uint64_t kPlace = GuestRam::BASE;
        return {.descriptors = kPlace,
                .available = kPlace + 0x1000,
                .used = kPlace + 0x2000,
                .size = entries(),
                .base = 7};
    }
    [[nodiscard]] bool accepts(const RingSetup& setup, std::uint32_t queue = 1) {
        device_->set_ring(queue, setup);
        const Entries entries = recording_.take();
        EXPECT_LE(entries.size(), 1);
        return !has_fault(entries);
    }

    GuestRam ram_;
    Recording recording_;
    std::unique_ptr<Device> device_ = make_device(GetParam(), {}, recording_);
};

INSTANTIATE_TEST_SUITE_P(Device, QueueSetup, testing::Values(Profile::primary, Profile::small),
                         [](const testing::TestParamInfo<Profile>& profile) {
                             return profile.param == Profile::primary ? "primary" : "small";
                         });

TEST_P(QueueSetup, EveryQueueTakesARing) {
    for (std::uint32_t queue = 0; queue < queues(); ++queue) {
        RingSetup setup = ring();
        setup.base = static_cast<std::uint16_t>(65'535 - queue);
        EXPECT_EQ(device_->next_fetch(queue), 0);
        EXPECT_TRUE(accepts(setup, queue));
        EXPECT_EQ(device_->next_fetch(queue), 65'535 - queue);  // VHU-04.
    }
    EXPECT_FALSE(accepts(ring(), queues()));
}

TEST_P(QueueSetup, SizeIsAPowerOfTwoUpToTheProfile) {
    RingSetup setup = ring();
    for (const std::uint32_t size : {0U, 3U, entries() - 1U, entries() + 1U, entries() * 2U}) {
        setup.size = static_cast<std::uint16_t>(size);
        EXPECT_FALSE(accepts(setup)) << size;
    }
    for (std::uint32_t size = 1; size <= entries(); size *= 2) {
        setup.size = static_cast<std::uint16_t>(size);
        EXPECT_TRUE(accepts(setup)) << size;
    }
}

TEST_P(QueueSetup, RingsAreAligned) {
    struct Case {
        std::uint64_t RingSetup::* part;
        std::uint64_t alignment;
    };
    for (const auto& [part, alignment] : {Case{.part = &RingSetup::descriptors, .alignment = 16},
                                          Case{.part = &RingSetup::available, .alignment = 2},
                                          Case{.part = &RingSetup::used, .alignment = 4}}) {
        RingSetup setup = ring();
        setup.*part += alignment / 2;
        EXPECT_FALSE(accepts(setup)) << alignment;
        setup.*part += alignment / 2;
        EXPECT_TRUE(accepts(setup)) << alignment;
    }
}

TEST_P(QueueSetup, EveryPartLiesInMemory) {
    constexpr std::uint64_t kEnd = GuestRam::BASE + GuestRam::SIZE;
    struct Case {
        std::uint64_t RingSetup::* part;
        std::uint64_t bytes;
        std::uint64_t alignment;
    };
    const std::uint64_t size = entries();
    for (const auto& [part, bytes, alignment] :
         {Case{.part = &RingSetup::descriptors, .bytes = 16 * size, .alignment = 16},
          Case{.part = &RingSetup::available, .bytes = 4 + (2 * size), .alignment = 2},
          Case{.part = &RingSetup::used, .bytes = 4 + (8 * size), .alignment = 4}}) {
        RingSetup setup = ring();
        setup.*part = kEnd - bytes;
        EXPECT_TRUE(accepts(setup)) << bytes;
        setup.*part += alignment;
        EXPECT_FALSE(accepts(setup)) << bytes;
        setup.*part = GuestRam::BASE - alignment;
        EXPECT_FALSE(accepts(setup)) << bytes;
    }
}

TEST_P(QueueSetup, RingIsFixedWhileTheHostHasTheQueueOn) {
    device_->set_host_enable(1, true);
    static_cast<void>(recording_.take());
    EXPECT_FALSE(accepts(ring()));
    EXPECT_EQ(device_->next_fetch(1), 0);  // The refused call changed nothing.
    device_->set_host_enable(1, false);
    static_cast<void>(recording_.take());
    EXPECT_TRUE(accepts(ring()));
}

TEST_P(QueueSetup, MemoryIsReplacedAsAWhole) {
    GuestRam other{0x900000, 0x4000};
    device_->set_memory(std::array{other.region()});
    EXPECT_FALSE(accepts(ring()));
    device_->set_memory(std::array{other.region(), ram_.region()});
    EXPECT_TRUE(accepts(ring()));
    // Impossible, so the old one stays.
    std::vector<std::byte> bytes(16);
    constexpr std::uint64_t kLast = std::numeric_limits<std::uint64_t>::max();
    device_->set_memory(std::array{GuestRegion{.address = kLast - 15, .bytes = bytes}});
    EXPECT_EQ(recording_.take(), Entries{fault(0)});
    EXPECT_TRUE(accepts(ring()));
    device_->set_memory(std::array{GuestRegion{.address = kLast - 16, .bytes = bytes}});
    EXPECT_EQ(recording_.take(), Entries{});
    EXPECT_FALSE(accepts(ring()));
}

TEST_P(QueueSetup, DoorbellIsLegalInEveryState) {
    device_->ring_doorbell(queues() - 1);
    EXPECT_EQ(recording_.take(), Entries{});
    device_->ring_doorbell(queues());
    EXPECT_EQ(recording_.take(), Entries{fault(0)});
}

TEST_P(QueueSetup, QuestionAboutNoQueueIsAFault) {
    static_cast<void>(device_->next_fetch(queues()));
    EXPECT_EQ(recording_.take(), Entries{fault(0)});
    device_->close();
    EXPECT_EQ(recording_.take(), Entries{mark(0, Observed::closed)});
}

TEST_P(QueueSetup, PeekReadsWithoutATrace) {
    EXPECT_EQ(device_->peek(REG_HW_ID), 0x4E494331);
    EXPECT_EQ(device_->peek(REG_BOOT_COUNT), 1);
    EXPECT_EQ(device_->peek(REG_LINK_STATE), 1);
    EXPECT_EQ(device_->peek(REG_WDOG_FEED), 0);       // Write-only.
    EXPECT_EQ(device_->peek(REG_LINK_STATE + 2), 0);  // Not aligned.
    EXPECT_EQ(device_->peek(0xFFC), 0);
    EXPECT_EQ(recording_.take(), Entries{});
    EXPECT_EQ(device_->now_ns(), 0);
}

}  // namespace
}  // namespace nic
