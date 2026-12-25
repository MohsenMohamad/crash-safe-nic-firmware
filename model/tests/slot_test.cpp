// The control command window and CC_DONE.

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <vector>

#include "interface/registers.h"
#include "interface/settings.h"
#include "interface/testbench.hpp"
#include "model/tests/recording.hpp"

namespace nic {
namespace {

constexpr std::uint32_t kMisuse = 1U << 3U;

/// Byte `i` is `first + i`, modulo 251, so that no two words in a row are equal.
std::vector<std::uint8_t> counting(std::size_t size, std::uint32_t first = 1) {
    std::vector<std::uint8_t> bytes(size);
    for (std::size_t i = 0; i < size; ++i) {
        bytes[i] = static_cast<std::uint8_t>((first + i) % 251);
    }
    return bytes;
}

class Slot : public testing::Test {
  public:
    Slot() { power_on(0); }

    void power_on(std::uint32_t cc_seq) {
        PowerOn options;
        options.cc_seq = cc_seq;
        recording_.restart();
        device_ = make_device(Profile::small, options, recording_);
        device_->write(at(REG_EV_PENDING), 0xFF);
        static_cast<void>(recording_.take());
    }

    [[nodiscard]] std::uint32_t peek(std::uint32_t offset) const {
        return device_->read(at(offset));
    }
    [[nodiscard]] std::uint32_t command_word(std::uint32_t offset) const {
        return device_->read(COMMAND_BASE + offset);
    }
    /// Writes CC_DONE, which has to give this event and nothing else.
    void expect_done(std::uint32_t value, std::uint32_t event_number) {
        static_cast<void>(recording_.take());
        const std::uint64_t now = device_->now_ns();
        device_->write(at(REG_CC_DONE), value);
        EXPECT_EQ(recording_.take(),
                  (Entries{write(now, at(REG_CC_DONE), value), event(now, event_number)}));
    }

    Recording recording_;
    std::unique_ptr<Device> device_;
};

TEST_F(Slot, WindowHoldsTheCommand) {
    device_->post_command(std::vector<std::uint8_t>{0x02, 0x00, 0x64, 0x01, 0x7F});
    EXPECT_EQ(command_word(0), 0x01640002);
    EXPECT_EQ(command_word(4) & 0xFFU, 0x7F);
}

TEST_F(Slot, WindowHoldsTheFirst4096Bytes) {
    for (const std::size_t size : {std::size_t{4096}, std::size_t{4097}, std::size_t{9000}}) {
        power_on(0);
        const std::vector<std::uint8_t> bytes = counting(size);
        device_->post_command(bytes);
        for (std::uint32_t offset = 0; offset < 4096; offset += 4) {
            const std::uint32_t expected = std::uint32_t{bytes[offset]} |
                                           (std::uint32_t{bytes[offset + 1]} << 8U) |
                                           (std::uint32_t{bytes[offset + 2]} << 16U) |
                                           (std::uint32_t{bytes[offset + 3]} << 24U);
            EXPECT_EQ(command_word(offset), expected) << offset;
        }
        EXPECT_FALSE(has_fault(recording_.take()));
        static_cast<void>(command_word(4096));
        EXPECT_TRUE(has_fault(recording_.take()));
    }
}

TEST_F(Slot, WindowIsReadOnly) {
    device_->post_command(counting(8));
    for (const std::uint32_t offset : {0U, 4U, 4092U}) {
        const std::uint32_t before = command_word(offset);
        static_cast<void>(recording_.take());
        device_->write(COMMAND_BASE + offset, ~before);
        EXPECT_TRUE(has_fault(recording_.take()));
        EXPECT_EQ(command_word(offset), before);
    }
}

// Every byte can be read, whether it belongs to a command or not, and is the same in
// every run.
TEST_F(Slot, UndefinedBytesAreTheSameInEveryRun) {
    std::vector<std::vector<std::uint32_t>> runs;
    for (int run = 0; run < 2; ++run) {
        power_on(0);
        std::vector<std::uint32_t> words = {command_word(0), command_word(4092)};
        device_->post_command(counting(4096));
        expect_done(1, EVENT_CTRL);
        words.push_back(command_word(0));
        words.push_back(command_word(4092));
        device_->post_command(counting(5));
        words.push_back(command_word(4));
        words.push_back(command_word(8));
        EXPECT_FALSE(has_fault(recording_.take()));
        runs.push_back(words);
    }
    EXPECT_EQ(runs[0], runs[1]);
}

TEST_F(Slot, DoneEmptiesTheSlotOnce) {
    device_->post_command(counting(9));
    expect_done(0x00000001, EVENT_CTRL);
    EXPECT_EQ(peek(REG_CC_STATE), 0);
    EXPECT_EQ(peek(REG_CC_SEQ), 1);
    EXPECT_EQ(peek(REG_ERR_STICKY), 0);
    // The same write again names an empty slot.
    expect_done(0x00000001, EVENT_FATAL);
    EXPECT_EQ(peek(REG_ERR_STICKY), kMisuse);
    EXPECT_EQ(peek(REG_CC_SEQ), 1);
    device_->post_command(counting(3, 40));
    EXPECT_EQ(peek(REG_CC_SEQ), 2);
    EXPECT_EQ(peek(REG_CC_STATE), 0x00030001);
    EXPECT_EQ(command_word(0) & 0xFFFFFFU, 0x2A2928);
}

TEST_F(Slot, DoneNeedsTheNumber) {
    power_on(0x0001FFFE);
    device_->post_command(counting(12));  // Number 0x0001FFFF.
    for (const std::uint32_t wrong : {0xFFFEU, 0x0000U, 0x7FFFU, 0xFEFFU}) {
        device_->write(at(REG_ERR_STICKY), kMisuse);
        expect_done(wrong, EVENT_FATAL);
        EXPECT_EQ(peek(REG_CC_STATE), 0x000C0001);
        EXPECT_EQ(command_word(0), 0x04030201);
    }
    expect_done(0xFFFF, EVENT_CTRL);

    // The low half is 0 now, and the high half is no part of the write.
    device_->post_command(counting(2));
    EXPECT_EQ(peek(REG_CC_SEQ), 0x00020000);
    expect_done(0x00000000, EVENT_CTRL);
}

TEST_F(Slot, NumberWraps) {
    power_on(0xFFFFFFFF);
    EXPECT_EQ(peek(REG_CC_SEQ), 0xFFFFFFFF);
    device_->post_command(counting(2));
    EXPECT_EQ(peek(REG_CC_SEQ), 0);
    expect_done(0, EVENT_CTRL);
}

TEST_F(Slot, AnyStatusByteAndReservedBitsAreAccepted) {
    std::uint32_t number = 0;
    for (const std::uint32_t upper : {0x00000000U, 0x00010000U, 0x00FF0000U, 0xFF000000U}) {
        device_->post_command(counting(2));
        ++number;
        expect_done(upper | number, EVENT_CTRL);
        EXPECT_EQ(peek(REG_CC_STATE), 0);
    }
    EXPECT_EQ(peek(REG_ERR_STICKY), 0);
}

TEST_F(Slot, NothingToFinishAtPowerOn) {
    expect_done(0, EVENT_FATAL);  // The number would be right.
    EXPECT_EQ(peek(REG_ERR_STICKY), kMisuse);
    EXPECT_EQ(peek(REG_CC_STATE), 0);
}

// Race R7.
TEST_F(Slot, CpuStartKeepsTheCommand) {
    device_->post_command(counting(8));
    device_->restart_cpu(1);
    EXPECT_EQ(peek(REG_CC_STATE), 0x00080001);
    EXPECT_EQ(command_word(4), 0x08070605);
    expect_done(1, EVENT_CTRL);
}

}  // namespace
}  // namespace nic
