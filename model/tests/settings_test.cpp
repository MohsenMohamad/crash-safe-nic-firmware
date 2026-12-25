// The settings window, the two banks and TBL_CTL.

#include "interface/settings.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <vector>

#include "interface/registers.h"
#include "interface/testbench.hpp"
#include "model/tests/recording.hpp"

namespace nic {
namespace {

// TBL_CTL.
constexpr std::uint32_t kBegin = 1;
constexpr std::uint32_t kCommit = 2;
constexpr std::uint32_t kDefaults = 3;

constexpr std::uint32_t kWindow = 0x1000;
constexpr std::uint32_t kMisuse = 1U << 1U;

/// Offsets from `first` to `last`, both included, with the bits that the
/// specification names. Copied by hand from its table.
struct Range {
    std::uint32_t first = 0;
    std::uint32_t last = 0;
    std::uint32_t bits = 0xFFFFFFFF;
    std::uint32_t step = 4;
};

struct Word {
    std::uint32_t offset = 0;
    std::uint32_t bits = 0;
};

std::vector<Word> listed_words(Profile profile) {
    std::vector<Range> ranges = {
        {.first = 0x000, .last = 0x000, .bits = 0xF},
        {.first = 0x004, .last = 0x008},
        {.first = 0x00C, .last = 0x00C, .bits = 0xFFFF},
        {.first = 0x010, .last = 0x014},
        {.first = 0x018, .last = 0x018, .bits = 0xFFFFFF01},
        {.first = 0x01C, .last = 0x01C},
        {.first = 0x020, .last = 0x044},
        {.first = 0x100, .last = 0x17C},
        {.first = 0x200, .last = 0x3FC},
    };
    if (profile == Profile::primary) {
        // 8 queues, 16 and 32 entries.
        ranges.push_back({.first = 0x060, .last = 0x09C});
        ranges.push_back({.first = 0x400, .last = 0x478, .step = 8});
        ranges.push_back({.first = 0x404, .last = 0x47C, .bits = 0xFFFF, .step = 8});
        ranges.push_back({.first = 0x480, .last = 0x578, .step = 8});
        ranges.push_back({.first = 0x484, .last = 0x57C, .bits = 0xFFFF, .step = 8});
    } else {
        // 4 queues, 2 and 2 entries.
        ranges.push_back({.first = 0x060, .last = 0x07C});
        ranges.push_back({.first = 0x400, .last = 0x408, .step = 8});
        ranges.push_back({.first = 0x404, .last = 0x40C, .bits = 0xFFFF, .step = 8});
        ranges.push_back({.first = 0x480, .last = 0x488, .step = 8});
        ranges.push_back({.first = 0x484, .last = 0x48C, .bits = 0xFFFF, .step = 8});
    }
    std::vector<Word> words;
    for (const Range& range : ranges) {
        for (std::uint32_t offset = range.first; offset <= range.last; offset += range.step) {
            words.push_back({.offset = offset, .bits = range.bits});
        }
    }
    return words;
}

class Settings : public testing::TestWithParam<Profile> {
  public:
    void power_on(std::uint32_t tbl_gen = 0) {
        PowerOn options;
        options.tbl_gen = tbl_gen;
        recording_.restart();
        device_ = make_device(GetParam(), options, recording_);
        device_->write(at(REG_EV_PENDING), 0xFF);
        static_cast<void>(recording_.take());
    }

    void control(std::uint32_t command) const { device_->write(at(REG_TBL_CTL), command); }
    void store(std::uint32_t offset, std::uint32_t value) const {
        device_->write(setting(offset), value);
    }

    /// The listed words, as the window shows them.
    [[nodiscard]] std::vector<std::uint32_t> window() const {
        std::vector<std::uint32_t> values;
        values.reserve(words_.size());
        for (const Word& word : words_) {
            values.push_back(device_->read(setting(word.offset)));
        }
        return values;
    }

    /// Fills the open bank with values that all differ.
    void fill(std::uint32_t seed) const {
        for (const Word& word : words_) {
            store(word.offset, pattern(seed, word));
        }
    }
    [[nodiscard]] std::vector<std::uint32_t> filled(std::uint32_t seed) const {
        std::vector<std::uint32_t> values;
        values.reserve(words_.size());
        for (const Word& word : words_) {
            values.push_back(pattern(seed, word) & word.bits);
        }
        return values;
    }

    [[nodiscard]] std::uint32_t peek(std::uint32_t offset) const {
        return device_->read(at(offset));
    }

    Recording recording_;
    std::unique_ptr<Device> device_;
    std::vector<Word> words_ = listed_words(GetParam());

  private:
    /// Distinct offsets give distinct low halves.
    [[nodiscard]] static std::uint32_t pattern(std::uint32_t seed, const Word& word) {
        return (word.offset * 0x00010001U) ^ (seed * 0x01010101U);
    }
};

INSTANTIATE_TEST_SUITE_P(Bank, Settings, testing::Values(Profile::primary, Profile::small),
                         [](const testing::TestParamInfo<Profile>& profile) {
                             return profile.param == Profile::primary ? "primary" : "small";
                         });

TEST_P(Settings, OnlyListedWordsExist) {
    power_on();
    control(kBegin);
    static_cast<void>(recording_.take());
    for (std::uint32_t offset = 0; offset < kWindow; offset += 4) {
        const auto found = std::ranges::find(words_, offset, &Word::offset);
        const bool listed = found != words_.end();
        static_cast<void>(device_->read(setting(offset)));
        EXPECT_NE(has_fault(recording_.take()), listed) << std::hex << offset;
        store(offset, 0xFFFFFFFF);
        EXPECT_NE(has_fault(recording_.take()), listed) << std::hex << offset;
        // Reserved bits are stored as 0.
        EXPECT_EQ(device_->read(setting(offset)), listed ? found->bits : 0) << std::hex << offset;
        static_cast<void>(recording_.take());
    }
}

TEST_P(Settings, PowerOnValues) {
    power_on();
    for (const Word& word : words_) {
        std::uint32_t expected = 0;
        if (word.offset == SET_PAIRS) {
            expected = 1;
        } else if (word.offset == SET_MAC_LOW) {
            expected = 0x43494E02;  // 02:4e:49:43
        } else if (word.offset == SET_MAC_HIGH) {
            expected = 0x0100;  // 00:01
        }
        EXPECT_EQ(device_->read(setting(word.offset)), expected) << std::hex << word.offset;
    }
    EXPECT_FALSE(has_fault(recording_.take()));
}

TEST_P(Settings, EveryWordHasItsOwnPlace) {
    power_on();
    control(kBegin);
    fill(1);
    EXPECT_EQ(window(), filled(1));
    control(kCommit);
    EXPECT_EQ(window(), filled(1));
    // BEGIN copies the active bank, not the one that was edited before it.
    control(kBegin);
    EXPECT_EQ(window(), filled(1));
    fill(2);
    EXPECT_EQ(window(), filled(2));
    device_->restart_cpu(1);
    EXPECT_EQ(window(), filled(1));
    control(kBegin);
    EXPECT_EQ(window(), filled(1));
}

TEST_P(Settings, OneWordChangesAlone) {
    power_on();
    control(kBegin);
    fill(1);
    control(kCommit);
    std::vector<std::uint32_t> expected = filled(1);
    for (std::size_t i = 0; i < words_.size(); i += 7) {
        control(kBegin);
        store(words_[i].offset, 0);
        control(kCommit);
        expected[i] = 0;
        EXPECT_EQ(window(), expected) << std::hex << words_[i].offset;
    }
}

TEST_P(Settings, CommitWithoutPackets) {
    power_on(7);
    static_cast<void>(recording_.take());
    const std::uint64_t start_ns = device_->now_ns();
    control(kBegin);
    store(SET_PAIRS, 2);
    EXPECT_EQ(peek(REG_TBL_GEN), 7);
    control(kCommit);
    EXPECT_EQ(peek(REG_TBL_GEN), 8);
    EXPECT_EQ(peek(REG_TBL_OLDEST), 8);
    EXPECT_EQ(device_->read(setting(SET_PAIRS)), 2);
    // The complete record: no level and no TABLE.
    EXPECT_EQ(recording_.take(), (Entries{write(start_ns, at(REG_TBL_CTL), kBegin),
                                          write(start_ns + 100, setting(SET_PAIRS), 2),
                                          read(start_ns + 200, at(REG_TBL_GEN), 7),
                                          write(start_ns + 300, at(REG_TBL_CTL), kCommit),
                                          read(start_ns + 400, at(REG_TBL_GEN), 8),
                                          read(start_ns + 500, at(REG_TBL_OLDEST), 8),
                                          read(start_ns + 600, setting(SET_PAIRS), 2)}));
}

TEST_P(Settings, GenerationWraps) {
    power_on(0xFFFFFFFF);
    EXPECT_EQ(peek(REG_TBL_OLDEST), 0xFFFFFFFF);
    control(kBegin);
    control(kCommit);
    EXPECT_EQ(peek(REG_TBL_GEN), 0);
    EXPECT_EQ(peek(REG_TBL_OLDEST), 0);
    device_->hold_old_generation(true);
    EXPECT_EQ(peek(REG_TBL_OLDEST), 0xFFFFFFFF);
}

TEST_P(Settings, RefusedWithoutATransaction) {
    for (const std::uint32_t command : {kCommit, kDefaults, 0U}) {
        power_on(7);
        // MAC_HIGH, because DEFAULTS would keep it and a write would not.
        const std::uint32_t address = command == 0 ? setting(SET_MAC_HIGH) : at(REG_TBL_CTL);
        const std::vector<std::uint32_t> before = window();
        static_cast<void>(recording_.take());
        const std::uint64_t now = device_->now_ns();
        device_->write(address, command);
        EXPECT_EQ(recording_.take(),
                  (Entries{write(now, address, command), event(now, EVENT_FATAL)}));
        EXPECT_EQ(peek(REG_ERR_STICKY), kMisuse);
        EXPECT_EQ(peek(REG_TBL_GEN), 7);
        EXPECT_EQ(window(), before);
        // The bit is set already, so nothing changes.
        static_cast<void>(recording_.take());
        const std::uint64_t again = device_->now_ns();
        device_->write(address, command);
        EXPECT_EQ(recording_.take(), Entries{write(again, address, command)});
        // The device is still usable.
        control(kBegin);
        store(SET_PAIRS, 2);
        control(kCommit);
        EXPECT_EQ(peek(REG_TBL_GEN), 8);
    }
}

TEST_P(Settings, BeginInsideATransactionKeepsTheShadow) {
    power_on();
    control(kBegin);
    fill(1);
    static_cast<void>(recording_.take());
    const std::uint64_t now = device_->now_ns();
    control(kBegin);
    EXPECT_EQ(recording_.take(),
              (Entries{write(now, at(REG_TBL_CTL), kBegin), event(now, EVENT_FATAL)}));
    EXPECT_EQ(peek(REG_ERR_STICKY), kMisuse);
    EXPECT_EQ(window(), filled(1));
    store(SET_PAIRS, 3);
    control(kCommit);
    EXPECT_EQ(peek(REG_TBL_GEN), 1);
    EXPECT_EQ(device_->read(setting(SET_PAIRS)), 3);
}

// TBL-03.
TEST_P(Settings, BeginWaitsForTheOldGeneration) {
    power_on();
    device_->hold_old_generation(true);
    static_cast<void>(recording_.take());
    control(kBegin);
    EXPECT_EQ(peek(REG_ERR_STICKY), kMisuse);
    device_->write(at(REG_ERR_STICKY), kMisuse);
    control(kCommit);  // No transaction was opened.
    EXPECT_EQ(peek(REG_ERR_STICKY), kMisuse);
    EXPECT_EQ(peek(REG_TBL_GEN), 0);
    device_->write(at(REG_ERR_STICKY), kMisuse);
    device_->hold_old_generation(false);
    control(kBegin);
    control(kCommit);
    EXPECT_EQ(peek(REG_ERR_STICKY), 0);
    EXPECT_EQ(peek(REG_TBL_GEN), 1);
}

TEST_P(Settings, OldGenerationCannotAppearInATransaction) {
    power_on();
    control(kBegin);
    static_cast<void>(recording_.take());
    device_->hold_old_generation(true);
    EXPECT_EQ(recording_.take(), Entries{fault(device_->now_ns())});
    EXPECT_EQ(peek(REG_TBL_OLDEST), 0);
    control(kCommit);
    static_cast<void>(recording_.take());
    device_->hold_old_generation(true);
    EXPECT_FALSE(has_fault(recording_.take()));
    EXPECT_EQ(peek(REG_TBL_OLDEST), 0);
}

TEST_P(Settings, DefaultsKeepTheMacAddressOfTheShadow) {
    power_on();
    control(kBegin);
    fill(1);
    control(kCommit);
    const std::vector<std::uint32_t> active = window();
    control(kBegin);
    store(SET_MAC_LOW, 0x44332211);
    store(SET_MAC_HIGH, 0x6655);
    control(kDefaults);
    const auto is_reset = [&] {
        for (const std::uint32_t offset :
             {SET_RX_MODE, SET_UNICAST_COUNT, SET_MULTICAST_COUNT, SET_RSS}) {
            EXPECT_EQ(device_->read(setting(offset)), 0) << std::hex << offset;
        }
        for (std::uint32_t offset = 0x200; offset < 0x400; offset += 4) {
            EXPECT_EQ(device_->read(setting(offset)), 0) << std::hex << offset;
        }
        const std::uint32_t coalescing_end = GetParam() == Profile::primary ? 0xA0 : 0x80;
        for (std::uint32_t offset = 0x60; offset < coalescing_end; offset += 4) {
            EXPECT_EQ(device_->read(setting(offset)), 0) << std::hex << offset;
        }
        EXPECT_EQ(device_->read(setting(SET_PAIRS)), 1);
        EXPECT_EQ(device_->read(setting(SET_MAC_LOW)), 0x44332211);
        EXPECT_EQ(device_->read(setting(SET_MAC_HIGH)), 0x6655);
    };
    is_reset();
    // The transaction is still open: a restart brings the active bank back.
    device_->restart_cpu(2);
    EXPECT_EQ(window(), active);

    control(kBegin);
    store(SET_MAC_LOW, 0x44332211);
    store(SET_MAC_HIGH, 0x6655);
    control(kDefaults);
    control(kCommit);
    is_reset();
    EXPECT_FALSE(has_fault(recording_.take()));
    EXPECT_EQ(peek(REG_ERR_STICKY), 0);
}

TEST_P(Settings, UnlistedControlValuesAreIgnored) {
    power_on();
    for (const bool open : {false, true}) {
        if (open) {
            control(kBegin);
            fill(3);
        }
        const std::vector<std::uint32_t> before = window();
        for (const std::uint32_t value : {0U, 4U, 0x101U, 0x80000002U, 0xFFFFFFFFU}) {
            static_cast<void>(recording_.take());
            const std::uint64_t now = device_->now_ns();
            control(value);
            EXPECT_EQ(recording_.take(), Entries{write(now, at(REG_TBL_CTL), value)});
        }
        EXPECT_EQ(window(), before);
        EXPECT_EQ(peek(REG_TBL_GEN), 0);
        EXPECT_EQ(peek(REG_ERR_STICKY), 0);
    }
    control(kCommit);
    EXPECT_EQ(peek(REG_TBL_GEN), 1);
}

// DEV-03 and race R8.
TEST_P(Settings, CpuStartDiscardsTheTransaction) {
    power_on(5);
    control(kBegin);
    fill(1);
    control(kCommit);
    control(kBegin);
    fill(2);
    static_cast<void>(recording_.take());
    device_->restart_cpu(2);
    EXPECT_EQ(recording_.take(), Entries{cpu_start(device_->now_ns(), 2)});
    EXPECT_EQ(window(), filled(1));
    EXPECT_EQ(peek(REG_TBL_GEN), 6);
    EXPECT_EQ(peek(REG_TBL_OLDEST), 6);
    control(kCommit);
    EXPECT_EQ(peek(REG_ERR_STICKY), kMisuse);
    EXPECT_EQ(window(), filled(1));
}

}  // namespace
}  // namespace nic
