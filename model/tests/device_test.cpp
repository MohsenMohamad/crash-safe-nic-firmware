// Registers of docs/spec/device-interface.md, through the interface of Device.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <vector>

#include "interface/registers.h"
#include "interface/settings.h"
#include "interface/testbench.hpp"
#include "model/tests/recording.hpp"

namespace nic {
namespace {

struct Register {
    std::uint32_t offset = 0;
    bool readable = false;
    bool writable = false;
    std::uint32_t primary = 0;  ///< Value after power-on, which includes the first CPU start.
    std::uint32_t small = 0;
};

constexpr std::uint32_t kQ0 = REG_QUEUE_BASE;

// Copied by hand from the tables of the specification. TIME_US is read at 0 ns.
constexpr std::array kGlobalRegisters = std::to_array<Register>({
    {.offset = 0x000, .readable = true, .primary = 0x4E494331, .small = 0x4E494331},
    {.offset = 0x004, .readable = true, .primary = 0x20100104, .small = 0x02020102},
    {.offset = 0x008, .readable = true},
    {.offset = 0x00C, .readable = true, .primary = 1, .small = 1},
    {.offset = 0x010, .writable = true},
    {.offset = 0x014, .readable = true},
    {.offset = 0x018, .readable = true},
    {.offset = 0x01C, .readable = true, .writable = true},
    {.offset = 0x020, .readable = true, .writable = true},
    {.offset = 0x024, .writable = true},
    {.offset = 0x028, .readable = true, .writable = true},
    {.offset = 0x02C, .writable = true},
    // DEV-06: all event bits except TIMER, and one bit for each of 9 or 5 queues.
    {.offset = 0x040, .readable = true, .writable = true, .primary = 0xDF, .small = 0xDF},
    {.offset = 0x044, .readable = true, .writable = true, .primary = 0x1FF, .small = 0x1F},
    {.offset = 0x048, .readable = true, .writable = true},
    {.offset = 0x060, .readable = true},
    {.offset = 0x064, .writable = true},
    {.offset = 0x068, .readable = true, .writable = true},
    {.offset = 0x06C, .readable = true, .writable = true},
    {.offset = 0x070, .readable = true},
    {.offset = 0x074, .readable = true},
    {.offset = 0x078, .readable = true, .primary = 1, .small = 1},
    {.offset = 0x07C, .readable = true, .primary = 10'000'000, .small = 1'000'000},
    {.offset = 0x080, .readable = true, .writable = true},
    {.offset = 0x0A0, .readable = true},
    {.offset = 0x0A4, .readable = true},
    {.offset = 0x0A8, .writable = true},
    {.offset = 0x0C0, .readable = true},
    {.offset = 0x100, .writable = true},
    {.offset = 0x104, .readable = true},
    {.offset = 0x108, .readable = true},
});

// Offsets within a queue. The registers of coalescing are not there yet.
constexpr std::array kQueueRegisters = std::to_array<Register>({
    {.offset = 0x00, .readable = true},                    // Q_STATE
    {.offset = 0x04, .writable = true},                    // Q_CMD
    {.offset = 0x08, .readable = true},                    // Q_HOST
    {.offset = 0x0C, .readable = true},                    // Q_INFLIGHT
    {.offset = 0x10, .readable = true},                    // Q_ERR
    {.offset = 0x14, .readable = true, .writable = true},  // Q_RATE
    {.offset = 0x18, .readable = true, .writable = true, .primary = 3'036, .small = 3'036},
    {.offset = 0x1C, .readable = true},                    // Q_BYTES
    {.offset = 0x20, .readable = true, .writable = true},  // Q_THROTTLED
    {.offset = 0x24, .readable = true},                    // Q_AGE_US
});

class EachProfile : public testing::TestWithParam<Profile> {
  public:
    [[nodiscard]] static bool primary() { return GetParam() == Profile::primary; }
    [[nodiscard]] static std::uint32_t queues() { return primary() ? 9 : 5; }

    [[nodiscard]] static std::vector<Register> registers() {
        std::vector<Register> all{kGlobalRegisters.begin(), kGlobalRegisters.end()};
        for (std::uint32_t queue = 0; queue < queues(); ++queue) {
            for (Register own : kQueueRegisters) {
                own.offset += kQ0 + (0x40 * queue);
                all.push_back(own);
            }
        }
        for (std::uint32_t counter = 0; counter < 16; ++counter) {
            all.push_back({.offset = 0x500 + (4 * counter), .readable = true});
        }
        return all;
    }

    [[nodiscard]] std::unique_ptr<Device> power_on(const PowerOn& options = {}) {
        recording_.restart();
        auto device = make_device(GetParam(), options, recording_);
        EXPECT_EQ(recording_.take(), Entries{cpu_start(0, 0)});
        return device;
    }

    /// Whether one read of a new device is legal. Checks the whole record.
    [[nodiscard]] bool read_is_legal(std::uint32_t address) {
        const auto device = power_on();
        const std::uint32_t value = device->read(address);
        const Entries entries = recording_.take();
        EXPECT_EQ(device->now_ns(), 100);
        if (entries == Entries{read(0, address, value)}) {
            return true;
        }
        EXPECT_EQ(entries, (Entries{read(0, address, 0), fault(0, address)}));
        return false;
    }

    [[nodiscard]] bool write_is_legal(std::uint32_t address) {
        const auto device = power_on();
        device->write(address, 0);
        const Entries entries = recording_.take();
        EXPECT_EQ(device->now_ns(), 100);
        EXPECT_EQ(entries.front(), write(0, address, 0));
        return !has_fault(entries);
    }

    Recording recording_;
};

INSTANTIATE_TEST_SUITE_P(Registers, EachProfile, testing::Values(Profile::primary, Profile::small),
                         [](const testing::TestParamInfo<Profile>& profile) {
                             return profile.param == Profile::primary ? "primary" : "small";
                         });

TEST_P(EachProfile, PowerOnValues) {
    for (const Register& expected : registers()) {
        if (expected.readable) {
            const std::uint32_t value = power_on()->read(at(expected.offset));
            EXPECT_EQ(value, primary() ? expected.primary : expected.small)
                << std::hex << expected.offset;
        }
    }
}

TEST_P(EachProfile, OnlyListedAccessesAreLegal) {
    const std::vector<Register> listed = registers();
    for (std::uint32_t offset = 0; offset < 0x1000; offset += 4) {
        const auto found = std::ranges::find(listed, offset, &Register::offset);
        const Register expected = found == listed.end() ? Register{} : *found;
        EXPECT_EQ(read_is_legal(at(offset)), expected.readable) << std::hex << offset;
        EXPECT_EQ(write_is_legal(at(offset)), expected.writable) << std::hex << offset;
    }
}

TEST_P(EachProfile, MisalignedAccessesAreFaults) {
    for (const std::uint32_t base : {at(REG_TIMER_CMP), std::uint32_t{RETAINED_BASE},
                                     std::uint32_t{SETTINGS_BASE}, std::uint32_t{COMMAND_BASE}}) {
        for (std::uint32_t shift = 1; shift < 4; ++shift) {
            EXPECT_FALSE(read_is_legal(base + shift));
            EXPECT_FALSE(write_is_legal(base + shift));
        }
    }
}

TEST_P(EachProfile, OtherPartsOfTheAddressMapAreFaults) {
    for (const std::uint32_t address :
         {0x00000000U, 0x3FFFFFFCU, 0x40002000U, 0x4000FFFCU, 0x40011000U, 0x40020000U, 0x40020100U,
          0x40020200U, 0x4002FFFCU, 0x40032000U, 0x80000000U, 0xFFFFFFFCU}) {
        EXPECT_FALSE(read_is_legal(address)) << std::hex << address;
        EXPECT_FALSE(write_is_legal(address)) << std::hex << address;
    }
}

TEST_P(EachProfile, RefusedWritesChangeNothing) {
    for (const Register& expected : registers()) {
        if (!expected.readable || expected.writable) {
            continue;
        }
        const auto device = power_on(with_seed(1));
        device->write(at(expected.offset), 0xFFFFFFFF);
        EXPECT_TRUE(has_fault(recording_.take()));
        for (const Register& other : registers()) {
            // 100 ns for each access stay below 1 µs only at the start.
            if (other.readable && other.offset != REG_TIME_US) {
                EXPECT_EQ(device->read(at(other.offset)), primary() ? other.primary : other.small)
                    << std::hex << expected.offset << " changed " << other.offset;
            }
        }
    }
}

TEST_P(EachProfile, WritableRegistersKeepListedBitsOnly) {
    struct Case {
        std::uint32_t offset;
        std::uint32_t written;
        std::uint32_t expected;
    };
    const auto device = power_on();
    // Timer registers and W1C registers have their own tests.
    for (const Case& c : std::to_array<Case>({
             {.offset = REG_FW_STATE, .written = 1, .expected = 1},
             {.offset = REG_FW_STATE, .written = 2, .expected = 2},
             {.offset = REG_FW_STATE, .written = 3, .expected = 2},      // Unlisted.
             {.offset = REG_FW_STATE, .written = 0x101, .expected = 2},  // Unlisted.
             {.offset = REG_FW_STATE, .written = 0, .expected = 0},
             {.offset = REG_FEAT_OFFER_LOW, .written = 0xFFFFFFFF, .expected = 0xFFFFFFFF},
             {.offset = REG_FEAT_OFFER_HIGH, .written = 0x12345678, .expected = 0x12345678},
             {.offset = REG_FEAT_OFFER_LOW, .written = 0x9ABCDEF0, .expected = 0x9ABCDEF0},
             {.offset = REG_HOST_STATUS, .written = 0xFFFFFFFF, .expected = 1},  // Reserved bits.
             {.offset = REG_HOST_STATUS, .written = 0xFFFFFFFE, .expected = 0},
         })) {
        device->write(at(c.offset), c.written);
        EXPECT_EQ(device->read(at(c.offset)), c.expected) << std::hex << c.offset;
    }
    EXPECT_EQ(device->read(at(REG_FEAT_OFFER_HIGH)), 0x12345678);
    EXPECT_FALSE(has_fault(recording_.take()));
}

TEST_P(EachProfile, OptionsReplaceIdentityOnly) {
    const auto device = power_on({.hw_id = 0, .interface_version = std::uint8_t{0xFF}});
    EXPECT_EQ(device->read(at(REG_HW_ID)), 0);
    EXPECT_EQ(device->read(at(REG_HW_CAPS)), primary() ? 0x2010FF04 : 0x0202FF02);
}

// HW_CAPS changes as it is read. The window still has the sizes of the profile.
TEST_P(EachProfile, HwCapsCanBeReplaced) {
    PowerOn options;
    options.hw_caps = 0x01010103;
    const auto device = power_on(options);
    EXPECT_EQ(device->read(at(REG_HW_CAPS)), 0x01010103);
    static_cast<void>(device->read(setting(primary() ? 0x57C : 0x48C)));
    device->set_host_enable(queues() - 1, true);
    EXPECT_FALSE(has_fault(recording_.take()));
    static_cast<void>(device->read(setting(primary() ? 0x580 : 0x490)));
    EXPECT_TRUE(has_fault(recording_.take()));

    options.interface_version = std::uint8_t{1};
    recording_.restart();
    const auto both = make_device(GetParam(), options, recording_);
    EXPECT_EQ(recording_.take(), (Entries{cpu_start(0, 0), fault(0)}));
}

TEST_P(EachProfile, RetainedRamIsSeededAndWritable) {
    constexpr std::uint32_t kLast = RETAINED_BASE + RETAINED_SIZE - 4;
    const auto contents = [this](std::uint64_t seed) {
        const auto device = power_on(with_seed(seed));
        std::vector<std::uint32_t> words;
        for (std::uint32_t address = RETAINED_BASE; address <= kLast; address += 4) {
            words.push_back(device->read(address));
        }
        EXPECT_FALSE(has_fault(recording_.take()));
        return words;
    };
    const std::vector<std::uint32_t> first = contents(1);
    EXPECT_EQ(first.size(), 2048);
    EXPECT_EQ(contents(1), first);
    EXPECT_NE(contents(2), first);
    EXPECT_GT(std::ranges::count_if(first, [](std::uint32_t word) { return word > 0xFFFF; }), 1900);

    const auto device = power_on(with_seed(1));
    device->write(RETAINED_BASE, 0x01020304);
    device->write(kLast, 0xA0B0C0D0);
    device->restart_cpu(1);
    EXPECT_EQ(device->read(RETAINED_BASE), 0x01020304);
    EXPECT_EQ(device->read(RETAINED_BASE + 4), first.at(1));
    EXPECT_EQ(device->read(kLast), 0xA0B0C0D0);
}

// DEV-03 and DEV-06, with every register at a value that a CPU start could spoil.
TEST_P(EachProfile, CpuStartChangesOnlyWhatIsListed) {
    PowerOn options = with_time(7);
    options.tbl_gen = 40;
    const auto device = power_on(options);
    device->write(at(REG_TBL_CTL), 1);
    device->write(at(REG_TBL_CTL), 2);
    device->write(at(REG_TIMER_CMP), 1'000'000);
    device->write(at(REG_TIMER_ON), 1);
    device->write(at(REG_FW_STATE), 1);
    device->write(at(REG_FEAT_OFFER_LOW), 0x11);
    device->write(at(REG_FEAT_OFFER_HIGH), 0x22);
    device->write(at(REG_HOST_STATUS), 1);
    device->set_misuse(0x12);
    device->set_link(true, 5'000'000);
    device->set_link(false, 1);
    device->set_host_enable(queues() - 1, true);
    device->set_driver_ok(0x3300000044);
    device->post_command(std::vector<std::uint8_t>(9));
    device->post_request(std::vector<std::uint8_t>(20));
    device->hold_old_generation(true);
    device->write(queue_at(1, REG_Q_RATE), 9'765);
    device->write(queue_at(1, REG_Q_BURST), 1'518);
    static_cast<void>(device->receive(std::vector<std::uint8_t>(13), device->now_ns(), 0));
    device->write(at(REG_EV_PENDING), 0xFFFFFFFF);
    device->write(at(REG_QUEUE_PENDING), 0xFFFFFFFF);
    device->raise_event(EVENT_TIMER);

    std::vector<Register> expected = registers();
    const auto change = [&](std::uint32_t offset, std::uint32_t value) {
        const auto found = std::ranges::find(expected, offset, &Register::offset);
        found->primary = value;
        found->small = value;
    };
    // Changed by the start.
    change(REG_START_CAUSE, 3);
    change(REG_BOOT_COUNT, 2);
    // Kept.
    change(REG_TIMER_CMP, 1'000'000);
    change(REG_FEAT_OFFER_LOW, 0x11);
    change(REG_FEAT_OFFER_HIGH, 0x22);
    change(REG_HOST_STATUS, 1);
    change(REG_ERR_STICKY, 0x12);
    change(REG_LINK_STATE, 0);
    change(REG_LINK_RATE, 5'000'000);
    change(REG_QUEUE_BASE + ((queues() - 1) * 0x40) + REG_Q_HOST, 1);
    change(REG_QUEUE_BASE + 0x40 + REG_Q_RATE, 9'765);
    change(REG_QUEUE_BASE + 0x40 + REG_Q_BURST, 1'518);
    change(0x500, 1);  // Received.
    change(0x508, 1);  // Dropped for its length.
    change(REG_HOST_STATE, 2);
    change(REG_FEAT_DRIVER_LOW, 0x44);
    change(REG_FEAT_DRIVER_HIGH, 0x33);
    change(REG_CC_STATE, 0x00090001);
    change(REG_CC_SEQ, 1);
    change(REG_MB_STATE, 0x00140001);
    change(REG_TBL_GEN, 41);
    change(REG_TBL_OLDEST, 40);

    static_cast<void>(recording_.take());
    device->restart_cpu(3);
    EXPECT_EQ(recording_.take(), Entries{cpu_start(device->now_ns(), 3)});
    for (const Register& r : expected) {
        if (r.readable && r.offset != REG_TIME_US) {
            EXPECT_EQ(device->read(at(r.offset)), primary() ? r.primary : r.small)
                << std::hex << r.offset;
        }
    }
}

TEST(Record, EndsWithClosed) {
    Recording recording;
    const auto device = make_device(Profile::small, {}, recording);
    device->run_until(250);
    static_cast<void>(recording.take());
    device->close();
    EXPECT_EQ(recording.take(), Entries{mark(250, Observed::closed)});
    // A use after the end takes the `closed` from the end of the record.
    device->set_link(false, 0);
    EXPECT_TRUE(has_fault(recording.take()));
}

TEST(Record, AccessesTake100Ns) {
    Recording recording;
    const auto device = make_device(Profile::small, {}, recording);
    device->run_until(50);
    static_cast<void>(recording.take());
    EXPECT_EQ(device->read(at(REG_BOOT_COUNT)), 1);
    device->write(at(REG_FW_STATE), 1);
    EXPECT_EQ(recording.take(),
              (Entries{read(50, at(REG_BOOT_COUNT), 1), write(150, at(REG_FW_STATE), 1)}));
    EXPECT_EQ(device->now_ns(), 250);
    device->run_until(250);
    EXPECT_EQ(recording.take(), Entries{});
    device->run_until(249);
    EXPECT_EQ(recording.take(), Entries{fault(250)});
    EXPECT_EQ(device->now_ns(), 250);
}

}  // namespace
}  // namespace nic
