// Frames on the device: their time, the generation that they hold, and the record. What a
// frame is classified as has its tests in classifier_test.cpp.

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <limits>
#include <memory>
#include <vector>

#include "interface/registers.h"
#include "interface/settings.h"
#include "interface/testbench.hpp"
#include "model/tests/frames.hpp"
#include "model/tests/recording.hpp"

namespace nic {
namespace {

// TBL_CTL.
constexpr std::uint32_t kBegin = 1;
constexpr std::uint32_t kCommit = 2;

constexpr std::uint64_t kStart = 10'000;
constexpr std::uint64_t kCtrlVlan = std::uint64_t{1} << 19U;

constexpr std::uint32_t kLength = DROP_BASE + 2;
constexpr std::uint32_t kLink = DROP_BASE + 3;
constexpr std::uint32_t kMode = DROP_BASE + 4;
constexpr std::uint32_t kVlan = DROP_BASE + 5;

constexpr std::array<std::uint8_t, 6> kStranger{0x02, 0x11, 0x22, 0x33, 0x44, 0x55};
constexpr std::uint32_t kTableBit = bit(EVENT_TABLE);

/// A device at 10 µs with no event pending.
class Packets : public testing::TestWithParam<Profile> {
  public:
    void power_on(std::uint32_t tbl_gen = 0) {
        PowerOn options;
        options.tbl_gen = tbl_gen;
        recording_.restart();
        device_ = make_device(GetParam(), options, recording_);
        device_->write(at(REG_EV_PENDING), 0xFF);
        device_->write(at(REG_QUEUE_PENDING), 0x1FF);
        device_->run_until(kStart);
        static_cast<void>(recording_.take());
    }

    void control(std::uint32_t command) const { device_->write(at(REG_TBL_CTL), command); }
    /// BEGIN, one write, COMMIT: 300 ns.
    void commit(std::uint32_t offset, std::uint32_t value) const {
        control(kBegin);
        device_->write(setting(offset), value);
        control(kCommit);
    }
    [[nodiscard]] std::uint32_t peek(std::uint32_t offset) const {
        return device_->read(at(offset));
    }
    /// Without the accesses of the test.
    [[nodiscard]] Entries events() {
        Entries entries = recording_.take();
        std::erase_if(entries, [](const Entry& entry) {
            return entry.kind == Observed::read || entry.kind == Observed::write;
        });
        return entries;
    }

    Recording recording_;
    std::unique_ptr<Device> device_;
};

INSTANTIATE_TEST_SUITE_P(Device, Packets, testing::Values(Profile::primary, Profile::small),
                         [](const testing::TestParamInfo<Profile>& profile) {
                             return profile.param == Profile::primary ? "primary" : "small";
                         });

// --- Time and order

TEST_P(Packets, BeginsAndEndsAtItsTimes) {
    power_on(9);
    EXPECT_EQ(device_->receive(to_address(kFactoryMac), kStart + 50, 1'000), 0);
    EXPECT_EQ(recording_.take(), Entries{});
    device_->run_until(kStart + 50);
    EXPECT_EQ(recording_.take(), Entries{});  // Due exactly then, so not applied yet.
    device_->run_until(kStart + 51);
    EXPECT_EQ(recording_.take(), Entries{begin(kStart + 50, 0, 9)});
    device_->run_until(kStart + 1'050);
    EXPECT_EQ(recording_.take(), Entries{});
    device_->run_until(kStart + 1'051);
    EXPECT_EQ(recording_.take(), Entries{end(kStart + 1'050, 0, 0)});
    EXPECT_EQ(peek(REG_EV_PENDING), 0);  // Nobody is told before stage 3.
}

TEST_P(Packets, NumbersFollowTheCalls) {
    power_on();
    EXPECT_EQ(device_->receive(Frame(1), kStart + 30, 100), 0);
    EXPECT_EQ(device_->receive(Frame(1), kStart + 10, 100), 1);
    EXPECT_EQ(device_->receive(Frame(1), kStart + 30, 5), 2);
    EXPECT_EQ(device_->receive(Frame(1), kStart + 20, 110), 3);
    device_->run_until(kStart + 1'000);
    EXPECT_EQ(recording_.take(),
              (Entries{begin(kStart + 10, 1, 0), begin(kStart + 20, 3, 0), begin(kStart + 30, 0, 0),
                       begin(kStart + 30, 2, 0), end(kStart + 35, 2, kLength),
                       end(kStart + 110, 1, kLength), end(kStart + 130, 0, kLength),
                       end(kStart + 130, 3, kLength)}));
}

TEST_P(Packets, ImpossibleFramesAreFaults) {
    power_on();
    constexpr std::uint64_t kLast = std::numeric_limits<std::uint64_t>::max();
    static_cast<void>(device_->receive(Frame(60), kStart - 1, 0));
    static_cast<void>(device_->receive(Frame(65'536), kStart, 0));
    static_cast<void>(device_->receive(Frame(60), kStart, kLast - kStart + 1));
    EXPECT_EQ(recording_.take(), (Entries{fault(kStart), fault(kStart), fault(kStart)}));
    // Their neighbors, and none of the calls above has taken a number.
    EXPECT_EQ(device_->receive(Frame(65'535), kStart, 0), 0);
    EXPECT_EQ(device_->receive(Frame(0), kStart, kLast - kStart), 1);
    device_->run_until(kStart + 1);
    EXPECT_EQ(recording_.take(),
              (Entries{begin(kStart, 0, 0), end(kStart, 0, kLength), begin(kStart, 1, 0)}));
}

// BEH-01: an end that is due comes before the next arrival, also at the same time.
TEST_P(Packets, FramesWithoutDurationFollowEachOther) {
    power_on();
    static_cast<void>(device_->receive(Frame(1), 15'000, 0));
    static_cast<void>(device_->receive(Frame(1), 15'000, 0));
    device_->run_until(20'000);
    EXPECT_EQ(recording_.take(), (Entries{begin(15'000, 0, 0), end(15'000, 0, kLength),
                                          begin(15'000, 1, 0), end(15'000, 1, kLength)}));
}

// The frame that started earlier ends before the access, the other one after it,
// although it was sent first.
TEST_P(Packets, EarlierStartEndsBeforeTheAccess) {
    power_on();
    static_cast<void>(device_->receive(Frame(1), 15'000, 0));
    static_cast<void>(device_->receive(Frame(1), 14'000, 1'000));
    device_->run_until(15'000);
    EXPECT_EQ(peek(REG_BOOT_COUNT), 1);
    EXPECT_EQ(recording_.take(), (Entries{begin(14'000, 1, 0), end(15'000, 1, kLength),
                                          read(15'000, at(REG_BOOT_COUNT), 1), begin(15'000, 0, 0),
                                          end(15'000, 0, kLength)}));
}

// All of BEH-01 at one time, for a device that is accessed then.
TEST_P(Packets, OrderAtOneTime) {
    power_on();
    device_->run_until(100'000'000 - 1'000);
    device_->write(at(REG_TIMER_CMP), 100'000);
    device_->write(at(REG_TIMER_ON), 1);
    static_cast<void>(device_->receive(Frame(1), 100'000'000, 7));
    static_cast<void>(device_->receive(Frame(1), 100'000'000 - 500, 500));
    device_->run_until(100'000'000);
    static_cast<void>(recording_.take());
    device_->set_link(false, 0);
    EXPECT_EQ(peek(REG_BOOT_COUNT), 2);
    EXPECT_EQ(recording_.take(),
              (Entries{level(100'000'000, at(REG_LINK_STATE), 0), event(100'000'000, EVENT_LINK),
                       end(100'000'000, 1, kLength), level(100'000'000, at(REG_TIMER_ON), 0),
                       event(100'000'000, EVENT_TIMER), cpu_start(100'000'000, 1),
                       read(100'000'000, at(REG_BOOT_COUNT), 2), begin(100'000'000, 0, 0),
                       end(100'000'007, 0, kLength)}));
}

TEST_P(Packets, EveryTimeWithinAnAccess) {
    power_on();
    for (const std::uint64_t offset : {0U, 1U, 99U, 100U}) {
        static_cast<void>(device_->receive(Frame(1), kStart + offset, 100));
    }
    static_cast<void>(peek(REG_BOOT_COUNT));
    EXPECT_EQ(recording_.take(), (Entries{read(kStart, at(REG_BOOT_COUNT), 1), begin(kStart, 0, 0),
                                          begin(kStart + 1, 1, 0), begin(kStart + 99, 2, 0)}));
    static_cast<void>(peek(REG_BOOT_COUNT));
    EXPECT_EQ(recording_.take(),
              (Entries{end(kStart + 100, 0, kLength), read(kStart + 100, at(REG_BOOT_COUNT), 1),
                       begin(kStart + 100, 3, 0), end(kStart + 101, 1, kLength),
                       end(kStart + 199, 2, kLength)}));
}

// --- What a frame takes at its start

// RXC-02: one frame that starts before a change and ends behind it, and one after it.
TEST_P(Packets, LinkFeaturesAndBankCountAtTheStart) {
    struct Change {
        std::uint32_t before;
        std::uint32_t after;
        void (*apply)(Device&);
    };
    const Frame tagged = ethernet(0x88B5, Frame(40), 5);
    for (const Change& change : std::to_array<Change>({
             {.before = 0, .after = kLink, .apply = [](Device& d) { d.set_link(false, 0); }},
             {.before = 0, .after = kVlan, .apply = [](Device& d) { d.set_driver_ok(kCtrlVlan); }},
             {.before = 0,
              .after = kMode,
              .apply =
                  [](Device& d) {
                      d.write(at(REG_TBL_CTL), kBegin);
                      d.write(setting(SET_MAC_LOW), 0);
                      d.write(at(REG_TBL_CTL), kCommit);
                  }},
         })) {
        power_on();
        static_cast<void>(device_->receive(tagged, kStart + 10, 5'000));
        device_->run_until(kStart + 1'000);
        change.apply(*device_);
        static_cast<void>(device_->receive(tagged, kStart + 2'000, 5'000));
        device_->run_until(kStart + 10'000);
        Entries ends = recording_.take();
        std::erase_if(ends, [](const Entry& e) { return e.kind != Observed::classify_end; });
        EXPECT_EQ(ends, (Entries{end(kStart + 5'010, 0, change.before),
                                 end(kStart + 7'000, 1, change.after)}));
    }
}

// Decision 41: FEAT_DRIVER keeps its value while DRIVER_OK is clear.
TEST_P(Packets, FeaturesStayOverAResetRequest) {
    power_on();
    device_->set_driver_ok(~kCtrlVlan);
    static_cast<void>(device_->receive(ethernet(0x88B5, Frame(40), 5), kStart, 0));
    device_->run_until(kStart + 10);
    EXPECT_EQ(events().back(), end(kStart, 0, 0));
    device_->set_driver_ok(kCtrlVlan);
    device_->request_reset();
    static_cast<void>(device_->receive(ethernet(0x88B5, Frame(40), 5), kStart + 10, 0));
    device_->run_until(kStart + 20);
    EXPECT_EQ(events().back(), end(kStart + 10, 1, kVlan));
}

// The frame arrives at the time of the COMMIT access and follows it.
TEST_P(Packets, ArrivalAtTheCommitUsesTheNewBank) {
    power_on(3);
    static_cast<void>(device_->receive(to_address(kStranger), kStart + 100, 50));
    static_cast<void>(device_->receive(to_address(kStranger), kStart + 200, 50));
    commit(SET_RX_MODE, 1);
    EXPECT_EQ(events(), (Entries{begin(kStart + 100, 0, 3), end(kStart + 150, 0, kMode),
                                 begin(kStart + 200, 1, 4), end(kStart + 250, 1, 0)}));
}

// The size of the filter tables is that of the profile.
TEST_P(Packets, LastFilterEntryOfTheProfile) {
    power_on();
    const bool primary = GetParam() == Profile::primary;
    control(kBegin);
    device_->write(setting(primary ? 0x478 : 0x408), 0x33221102);
    device_->write(setting(primary ? 0x47C : 0x40C), 0x5544);
    device_->write(setting(SET_UNICAST_COUNT), primary ? 16 : 2);
    control(kCommit);
    static_cast<void>(device_->receive(to_address(kStranger), device_->now_ns(), 0));
    device_->run_until(device_->now_ns() + 1);
    EXPECT_EQ(events().back(), end(device_->now_ns() - 1, 0, 0));
}

// --- Generations

TEST_P(Packets, CommitWhileAFrameHoldsTheOldGeneration) {
    power_on(6);
    static_cast<void>(device_->receive(to_address(kFactoryMac), kStart, 2'000));
    commit(SET_PAIRS, 2);
    EXPECT_EQ(events(), (Entries{begin(kStart, 0, 6), event(kStart + 200, EVENT_TABLE)}));
    EXPECT_EQ(peek(REG_TBL_GEN), 7);
    EXPECT_EQ(peek(REG_TBL_OLDEST), 6);
    device_->write(at(REG_EV_PENDING), kTableBit);
    control(kBegin);  // TBL-03.
    EXPECT_EQ(peek(REG_ERR_STICKY), 2);
    device_->run_until(kStart + 2'000);
    static_cast<void>(recording_.take());
    EXPECT_EQ(peek(REG_TBL_OLDEST), 7);
    EXPECT_EQ(
        recording_.take(),
        (Entries{end(kStart + 2'000, 0, 0), level(kStart + 2'000, at(REG_TBL_OLDEST), 7),
                 event(kStart + 2'000, EVENT_TABLE), read(kStart + 2'000, at(REG_TBL_OLDEST), 7)}));
    control(kBegin);
    control(kCommit);
    EXPECT_EQ(peek(REG_TBL_GEN), 8);
}

TEST_P(Packets, OldestIsNotTheSmallestNumber) {
    power_on(0xFFFFFFFF);
    static_cast<void>(device_->receive(to_address(kFactoryMac), kStart, 2'000));
    control(kBegin);
    control(kCommit);
    EXPECT_EQ(peek(REG_TBL_GEN), 0);
    EXPECT_EQ(peek(REG_TBL_OLDEST), 0xFFFFFFFF);
    static_cast<void>(recording_.take());
    device_->run_until(kStart + 2'001);
    EXPECT_EQ(recording_.take(),
              (Entries{end(kStart + 2'000, 0, 0), level(kStart + 2'000, at(REG_TBL_OLDEST), 0),
                       event(kStart + 2'000, EVENT_TABLE)}));
}

// Only the last frame of the old generation moves TBL_OLDEST. Frames of the new one
// have no say, and dropped frames hold their generation like the others.
TEST_P(Packets, LastOldFrameEndsTheGeneration) {
    power_on();
    static_cast<void>(device_->receive(to_address(kFactoryMac), kStart, 3'000));
    static_cast<void>(device_->receive(Frame(1), kStart, 5'000));
    static_cast<void>(device_->receive(to_address(kFactoryMac), kStart + 1'000, 1'000));
    static_cast<void>(device_->receive(to_address(kFactoryMac), kStart + 1'000, 9'000));
    control(kBegin);
    control(kCommit);
    static_cast<void>(recording_.take());
    device_->run_until(kStart + 4'999);
    EXPECT_EQ(recording_.take(), (Entries{begin(kStart + 1'000, 2, 1), begin(kStart + 1'000, 3, 1),
                                          end(kStart + 2'000, 2, 0), end(kStart + 3'000, 0, 0)}));
    EXPECT_EQ(peek(REG_TBL_OLDEST), 0);  // The read starts just before the end.
    EXPECT_EQ(peek(REG_TBL_OLDEST), 1);
    device_->write(at(REG_EV_PENDING), kTableBit);
    // Frame 3 holds the current generation, which is no reason to refuse a BEGIN.
    control(kBegin);
    control(kCommit);
    EXPECT_EQ(peek(REG_ERR_STICKY), 0);
    EXPECT_EQ(peek(REG_TBL_GEN), 2);
    EXPECT_EQ(peek(REG_TBL_OLDEST), 1);
    EXPECT_EQ(peek(REG_EV_PENDING), kTableBit);
}

// With no transaction between, a frame changes nothing that firmware can see.
TEST_P(Packets, FramesOfTheCurrentGenerationAreNoEvent) {
    power_on();
    static_cast<void>(device_->receive(to_address(kFactoryMac), kStart, 200));
    control(kBegin);
    EXPECT_EQ(peek(REG_TBL_OLDEST), 0);
    device_->run_until(kStart + 1'000);
    control(kCommit);
    EXPECT_EQ(events(), (Entries{begin(kStart, 0, 0), end(kStart + 200, 0, 0)}));
    EXPECT_EQ(peek(REG_ERR_STICKY), 0);
}

TEST_P(Packets, CpuStartKeepsFramesAndTheirGeneration) {
    power_on();
    static_cast<void>(device_->receive(to_address(kFactoryMac), kStart, 5'000));
    static_cast<void>(device_->receive(to_address(kFactoryMac), kStart + 4'000, 10));
    commit(SET_PAIRS, 2);
    device_->restart_cpu(2);
    EXPECT_EQ(peek(REG_TBL_OLDEST), 0);
    device_->write(at(REG_EV_PENDING), 0xFF);
    static_cast<void>(recording_.take());
    device_->run_until(kStart + 5'001);
    EXPECT_EQ(recording_.take(),
              (Entries{begin(kStart + 4'000, 1, 1), end(kStart + 4'010, 1, 0),
                       end(kStart + 5'000, 0, 0), level(kStart + 5'000, at(REG_TBL_OLDEST), 1),
                       event(kStart + 5'000, EVENT_TABLE)}));
}

// The injected generation lies below the one that a frame holds. The level of TABLE is
// whether the two registers are equal, so it does not change while a frame is the reason.
TEST_P(Packets, InjectedOldGenerationBesideAFrame) {
    power_on(20);
    static_cast<void>(device_->receive(to_address(kFactoryMac), kStart, 5'000));
    commit(SET_PAIRS, 2);
    static_cast<void>(recording_.take());
    std::uint64_t now = device_->now_ns();
    device_->hold_old_generation(true);
    EXPECT_EQ(recording_.take(), Entries{level(now, at(REG_TBL_OLDEST), 19)});
    device_->hold_old_generation(false);
    EXPECT_EQ(recording_.take(), Entries{level(now, at(REG_TBL_OLDEST), 20)});
    device_->hold_old_generation(true);
    static_cast<void>(recording_.take());
    device_->run_until(kStart + 5'001);
    EXPECT_EQ(recording_.take(),
              (Entries{end(kStart + 5'000, 0, 0), level(kStart + 5'000, at(REG_TBL_OLDEST), 20)}));
    now = device_->now_ns();
    device_->hold_old_generation(false);
    EXPECT_EQ(recording_.take(),
              (Entries{level(now, at(REG_TBL_OLDEST), 21), event(now, EVENT_TABLE)}));
}

TEST_P(Packets, TableEventCanBeLostAtEitherEnd) {
    for (const bool at_commit : {true, false}) {
        power_on();
        static_cast<void>(device_->receive(to_address(kFactoryMac), kStart, 1'000));
        if (at_commit) {
            device_->lose_next(EVENT_TABLE);
        }
        control(kBegin);
        control(kCommit);
        if (!at_commit) {
            device_->lose_next(EVENT_TABLE);
        }
        device_->run_until(kStart + 1'001);
        const auto kind = [&](bool lost) { return lost ? Observed::lost : Observed::pending; };
        EXPECT_EQ(events(),
                  (Entries{begin(kStart, 0, 0), event(kStart + 100, EVENT_TABLE, kind(at_commit)),
                           end(kStart + 1'000, 0, 0), level(kStart + 1'000, at(REG_TBL_OLDEST), 1),
                           event(kStart + 1'000, EVENT_TABLE, kind(!at_commit))}));
    }
}

// --- Configuration space and the view of the test

Entries config(std::uint64_t time_ns, const std::array<std::uint32_t, 6>& words) {
    Entries entries;
    for (std::uint32_t i = 0; i < 6; ++i) {
        entries.push_back({.time_ns = time_ns,
                           .kind = Observed::config_read,
                           .address = 4 * i,
                           .value = words.at(i)});
    }
    return entries;
}

TEST_P(Packets, ConfigurationSpace) {
    power_on();
    // mac, status and max_virtqueue_pairs, mtu, speed, duplex with the RSS sizes, hash types.
    std::array<std::uint32_t, 6> words{
        0x43494E02, 0x00000100, GetParam() == Profile::primary ? 4U : 2U,
        0xFFFFFFFF, 0x008028FF, 0x0000003F};
    device_->read_config();
    EXPECT_EQ(recording_.take(), config(kStart, words));
    EXPECT_EQ(device_->now_ns(), kStart);

    device_->write(at(REG_HOST_STATUS), 1);
    // The link itself is not shown, only what the firmware says about it.
    device_->set_link(false, 0);
    words[1] = 0x00010100;
    static_cast<void>(recording_.take());
    device_->read_config();
    EXPECT_EQ(recording_.take(), config(kStart + 100, words));
}

// CTL-14 and TBL-01: all six bytes, at the COMMIT and not before.
TEST_P(Packets, MacAddressChangesAtTheCommit) {
    power_on();
    device_->write(at(REG_HOST_STATUS), 1);
    std::array<std::uint32_t, 6> words{
        0x43494E02, 0x00010100, GetParam() == Profile::primary ? 4U : 2U,
        0xFFFFFFFF, 0x008028FF, 0x0000003F};
    control(kBegin);
    device_->write(setting(SET_MAC_LOW), 0x04030206);
    device_->write(setting(SET_MAC_HIGH), 0x0605);
    static_cast<void>(recording_.take());
    device_->read_config();
    EXPECT_EQ(recording_.take(), config(device_->now_ns(), words));
    EXPECT_EQ(device_->active_word(SET_MAC_LOW), 0x43494E02);
    control(kCommit);
    static_cast<void>(recording_.take());
    words[0] = 0x04030206;
    words[1] = 0x00010605;
    device_->read_config();
    EXPECT_EQ(recording_.take(), config(device_->now_ns(), words));
    // BEGIN and a write to the shadow change nothing here.
    control(kBegin);
    device_->write(setting(SET_MAC_LOW), 0);
    static_cast<void>(recording_.take());
    device_->read_config();
    EXPECT_EQ(recording_.take(), config(device_->now_ns(), words));
}

TEST_P(Packets, ActiveWordIsAViewOfTheTest) {
    power_on();
    control(kBegin);
    device_->write(setting(SET_VLAN + 0x1FC), 0x80000001);
    EXPECT_EQ(device_->active_word(SET_VLAN + 0x1FC), 0);
    control(kCommit);
    static_cast<void>(recording_.take());
    const std::uint64_t now = device_->now_ns();
    EXPECT_EQ(device_->active_word(SET_VLAN + 0x1FC), 0x80000001);
    EXPECT_EQ(device_->active_word(SET_PAIRS), 1);
    EXPECT_EQ(device_->active_word(SET_MAC_HIGH), 0x0100);
    // No such word: behind a table, behind the window, unaligned.
    for (const std::uint32_t offset : {0x48U, 0x180U, 0x580U, 0x1000U, 0xFFFFFFFCU, 0x009U}) {
        EXPECT_EQ(device_->active_word(offset), 0) << offset;
    }
    EXPECT_EQ(device_->now_ns(), now);
    EXPECT_EQ(recording_.take(), Entries{});
}

}  // namespace
}  // namespace nic
