// The list of firmware_varying_words. Two runs of one long story that differ only in listed
// words have to do the same, and no other word may take new values forever.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <span>
#include <utility>
#include <vector>

#include "firmware/tests/commands.hpp"
#include "firmware/tests/scripted_device.hpp"
#include "interface/firmware_port.h"
#include "interface/registers.h"

namespace {

constexpr std::uint32_t header_magic = 0x0FF8;
constexpr std::uint32_t header_count = 0x0FFC;
constexpr std::uint32_t records = 0x1000;
constexpr std::uint32_t record_count = 256;
constexpr std::uint32_t record_size = 8;
constexpr std::uint32_t control_queue = 8;
constexpr std::uint32_t stuck_age = 20'001;

using Words = std::vector<std::uint32_t>;

std::span<const firmware_word> listed() {
    const firmware_words words = firmware_varying_words();
    return {words.words, words.count};
}

std::set<std::uint32_t> listed_offsets() {
    std::set<std::uint32_t> offsets;
    for (const firmware_word& word : listed()) {
        offsets.insert(word.offset);
    }
    return offsets;
}

Words state_words() {
    const firmware_memory memory = firmware_state();
    Words words(memory.size / sizeof(std::uint32_t));
    std::memcpy(words.data(), memory.data, memory.size);
    return words;
}

void set_state_words(const Words& words) {
    const firmware_memory memory = firmware_state();
    std::memcpy(memory.data, words.data(), memory.size);
}

// The comparison of DEV-01.
bool is_reached(std::uint32_t time, std::uint32_t now) { return now - time <= INT32_MAX; }

// Where a story begins. Nothing that the firmware does may depend on it.
struct Origin {
    std::uint32_t time = 1'000'000;
    std::uint32_t number = 1;   // CC_SEQ
    std::uint32_t records = 0;  // In a valid trace
};

// Times, command numbers and places in the trace, counted from the origin.
Access relative(Access access, const Origin& origin) {
    if (access.address == address_of(REG_TIME_US) || access.address == address_of(REG_TIMER_CMP)) {
        access.value -= origin.time;
    } else if (access.address == address_of(REG_CC_SEQ)) {
        access.value -= origin.number;
    } else if (access.address == address_of(REG_CC_DONE)) {
        access.value = (access.value & 0xFFFF0000U) | ((access.value - origin.number) & 0xFFFFU);
    } else if (access.address == RETAINED_BASE + header_count) {
        access.value -= origin.records;
    } else if (access.address >= RETAINED_BASE + records) {
        const std::uint32_t offset = access.address - RETAINED_BASE - records;
        const std::uint32_t place = (offset / record_size) - origin.records;
        access.address = RETAINED_BASE + records + ((place % record_count) * record_size) +
                         (offset % record_size);
        if (offset % record_size == 0) {
            access.value -= origin.time;
        }
    }
    return access;
}

// What an exploration sees of an access: whether the timer fires at once and what a trace
// record says, but not when the timer fires later and where the record is.
Access essential(Access access, std::uint32_t now) {
    if (access.address == address_of(REG_TIMER_CMP)) {
        access.value = is_reached(access.value, now) ? 1 : 0;
    } else if (access.address == RETAINED_BASE + header_count) {
        access.value = 0;
    } else if (access.address >= RETAINED_BASE + records) {
        access.address = RETAINED_BASE + records + (access.address % record_size);
    }
    return access;
}

template <typename Function>
std::vector<Access> each(std::vector<Access> accesses, const Function& function) {
    std::ranges::transform(accesses, accesses.begin(), function);
    return accesses;
}

// The state at one moment, and what the next pass did.
struct Pass {
    Words state;
    std::uint32_t now = 0;
    std::uint32_t number = 0;  // CC_SEQ
    std::vector<Access> accesses;
};

Pass moment(ScriptedDevice& device) {
    return {.state = state_words(),
            .now = device.reg(REG_TIME_US),
            .number = device.reg(REG_CC_SEQ),
            .accesses = {}};
}

class Story {
  public:
    // Called before each pass.
    using Probe = std::function<void(const ScriptedDevice&)>;

    explicit Story(const Origin& origin, Probe probe = {})
        : origin_(origin), probe_(std::move(probe)) {
        device_.set_time(origin.time);
        device_.reg(REG_CC_SEQ) = origin.number;
        device_.retained(header_magic) = 0x54524143;
        device_.retained(header_count) = origin.records;
        EXPECT_TRUE(device_.start());
        device_.before_pass([this] { begin_pass(); });
        device_.take_accesses();
    }
    Story(const Story&) = delete;
    Story& operator=(const Story&) = delete;
    Story(Story&&) = delete;
    Story& operator=(Story&&) = delete;
    ~Story() = default;

    // Queues run, stop, stick and recover. Commands wait or are dropped. Events are lost, the
    // link changes, and the host resets the device.
    void tell() {
        begin_ = device_.reg(REG_TIME_US);
        run_and_recover_queues();
        execute_commands();
        change_link_and_lose_events();
        reset();
        finish_pass();
    }

    // The TIMER event is lost, until the watchdog is no longer fed.
    void lose_timer() {
        begin_ = device_.reg(REG_TIME_US);
        at(3'000, [](ScriptedDevice& device) { device.reg(REG_TIMER_ON) = 0; });
        at(65'000, [](ScriptedDevice&) {});
        finish_pass();
    }

    [[nodiscard]] const std::vector<Pass>& passes() const { return passes_; }
    [[nodiscard]] ScriptedDevice& device() { return device_; }

  private:
    void run_and_recover_queues() {
        at(0, [](ScriptedDevice& device) {
            device.negotiate(offered);
            for (std::uint32_t queue = 0; queue < device.queues(); queue++) {
                device.enable_queue(queue);
            }
            device.set_driver_ok();
        });
        at(3'000, [](ScriptedDevice& device) {
            for (const std::uint32_t queue : {0U, 1U, 2U, control_queue}) {
                device.set_in_flight(queue);
            }
        });
        at(5'000, [](ScriptedDevice& device) { device.enable_queue(1, false); });
        at(9'000, [](ScriptedDevice& device) { device.queue_reg(0, REG_Q_AGE_US) = stuck_age; });
        at(30'000, [](ScriptedDevice& device) { device.queue_reg(0, REG_Q_AGE_US) = 0; });
    }

    void execute_commands() {
        // It waits after COMMIT.
        at(50'000, [](ScriptedDevice& device) {
            device.hold();
            device.post(vlan_add(7));
        });
        at(54'000, [](ScriptedDevice& device) { device.release(); });
        // It waits before BEGIN, and the next one drops it. That one ends by a sweep.
        at(60'000, [](ScriptedDevice& device) {
            device.reg(REG_TBL_OLDEST) = device.reg(REG_TBL_GEN) - 1;
            device.post(vlan_add(8));
        });
        at(63'000, [](ScriptedDevice& device) { device.post(vlan_del(8)); });
        at(66'000,
           [](ScriptedDevice& device) { device.reg(REG_TBL_OLDEST) = device.reg(REG_TBL_GEN); });
    }

    void change_link_and_lose_events() {
        at(72'000, [](ScriptedDevice& device) {
            device.reg(REG_LINK_STATE) ^= 1U;
            device.raise(EVENT_LINK);
        });
        at(75'000, [](ScriptedDevice& device) {
            device.reg(REG_ERR_STICKY) = 2;
            device.raise(EVENT_FATAL);
        });
        at(82'000, [](ScriptedDevice& device) { device.queue_reg(1, REG_Q_HOST) = 1; });
        at(93'000, [](ScriptedDevice& device) {
            device.post(vlan_add(4'096));
            device.reg(REG_EV_PENDING) &= ~(1U << EVENT_CTRL);
        });
    }

    // It waits for queues that all stick, and then for an old generation.
    void reset() {
        at(121'000, [](ScriptedDevice& device) {
            for (std::uint32_t queue = 0; queue < device.queues(); queue++) {
                device.set_in_flight(queue);
            }
            device.reg(REG_TBL_OLDEST) = device.reg(REG_TBL_GEN) - 1;
            device.request_reset();
        });
        at(150'000, [](ScriptedDevice& device) { device.release(); });
        at(153'000, [](ScriptedDevice& device) {
            for (std::uint32_t queue = 0; queue < device.queues(); queue++) {
                device.enable_queue(queue, false);
            }
        });
        at(170'000, [](ScriptedDevice&) {});
    }

    // Lets the time go on. The mailbox event gives a pass every now and then.
    void at(std::uint32_t time, const std::function<void(ScriptedDevice&)>& action) {
        constexpr std::uint32_t mailbox_period = 900;
        while (device_.reg(REG_TIME_US) - begin_ + mailbox_period < time) {
            EXPECT_TRUE(device_.run_until(device_.reg(REG_TIME_US) + mailbox_period));
            device_.raise(EVENT_MBOX);
        }
        EXPECT_TRUE(device_.run_until(begin_ + time));
        action(device_);
    }

    void begin_pass() {
        finish_pass();
        passes_.push_back(moment(device_));
        if (probe_) {
            probe_(device_);
        }
    }

    void finish_pass() {
        std::vector<Access> accesses = device_.take_accesses();
        if (!passes_.empty() && !accesses.empty()) {
            passes_.back().accesses = std::move(accesses);
        }
    }

    ScriptedDevice device_;
    Origin origin_;
    Probe probe_;
    std::uint32_t begin_ = 0;
    std::vector<Pass> passes_;
};

// The class of a value. Two states with equal classes are one state to an exploration.
std::uint32_t class_of(const firmware_word& word, std::uint32_t value, const Pass& pass) {
    switch (word.kind) {
        case FIRMWARE_WORD_DUE:
            return is_reached(value + word.period, pass.now) ? 1 : 0;
        case FIRMWARE_WORD_AGE:
            return pass.now - value >= word.period ? 1 : 0;
        case FIRMWARE_WORD_CYCLE:
            return value % word.period;
        case FIRMWARE_WORD_NUMBER:
            return value == pass.number ? 1 : 0;
        default:
            ADD_FAILURE() << "kind " << word.kind;
            return 0;
    }
}

// The state with the class in place of each listed word.
Words classes_of(const Pass& pass) {
    Words state = pass.state;
    for (const firmware_word& word : listed()) {
        std::uint32_t& value = state.at(word.offset / 4);
        value = class_of(word, value, pass);
    }
    return state;
}

// The same state with other values of the same classes. Each is `distance` from the old one,
// unless its class ends before.
Words with_other_values(const Pass& pass, std::uint32_t distance) {
    Words state = pass.state;
    for (const firmware_word& word : listed()) {
        std::uint32_t& value = state.at(word.offset / 4);
        const std::uint32_t step = word.kind == FIRMWARE_WORD_CYCLE ? word.period : 1;
        const std::uint32_t other = value + (distance * step);
        if (class_of(word, other, pass) == class_of(word, value, pass)) {
            value = other;
        }
    }
    return state;
}

TEST(VaryingWords, AreDifferentWordsOfTheState) {
    EXPECT_EQ(listed_offsets().size(), listed().size());
    for (const firmware_word& word : listed()) {
        EXPECT_EQ(word.offset % 4, 0U);
        EXPECT_LT(word.offset, firmware_state().size);
    }
}

// Times, command numbers and the number of records all wrap in the second story. Both do the
// same, and their states differ in listed words only.
TEST(VaryingWords, AreTheOnlyOnesThatKnowWhereAStoryBegan) {
    const Origin early;
    const Origin wrapping{.time = 0U - 60'000, .number = 0U - 2, .records = 0U - 20};
    Story first(early);
    first.tell();
    Story second(wrapping);
    second.tell();
    ASSERT_EQ(first.passes().size(), second.passes().size());
    const std::set<std::uint32_t> offsets = listed_offsets();
    for (std::size_t index = 0; index < first.passes().size(); index++) {
        SCOPED_TRACE(index);
        const Pass& one = first.passes().at(index);
        const Pass& two = second.passes().at(index);
        ASSERT_EQ(each(one.accesses, [&](const Access& a) { return relative(a, early); }),
                  each(two.accesses, [&](const Access& a) { return relative(a, wrapping); }));
        for (std::uint32_t word = 0; word < one.state.size(); word++) {
            if (!offsets.contains(word * 4)) {
                ASSERT_EQ(one.state.at(word), two.state.at(word)) << "word " << word;
            }
        }
    }
    // The story went as it should.
    EXPECT_TRUE(first.device().faults().empty());
    EXPECT_EQ(first.device().resets(), 1);
    EXPECT_EQ(first.device().statuses(), (std::vector<std::uint32_t>{0, 0, 1}));
}

// Before each pass, a copy of the device gets the same state with other values of the same
// classes. Its pass does the same and ends in the same classes. So by induction nothing that
// follows can tell the two states apart.
class OtherValues : public testing::TestWithParam<std::int32_t> {
  public:
    static void expect_same_passes(void (Story::*part)()) {
        const auto distance = static_cast<std::uint32_t>(GetParam());
        std::vector<Pass> trials;
        std::vector<Words> ends;
        Story story({}, [&](const ScriptedDevice& original) {
            const Words saved = state_words();
            ScriptedDevice device = original;
            device.before_pass({});
            device.take_accesses();
            set_state_words(with_other_values(moment(device), distance));
            trials.push_back(moment(device));
            EXPECT_TRUE(device.pass().has_value());
            trials.back().accesses = device.take_accesses();
            ends.push_back(classes_of(moment(device)));

            set_state_words(saved);
            device = original;
            device.before_pass({});
            EXPECT_TRUE(device.pass().has_value());
            EXPECT_EQ(ends.back(), classes_of(moment(device))) << "after pass " << ends.size();
            set_state_words(saved);
        });
        (story.*part)();
        ASSERT_EQ(story.passes().size(), trials.size());
        for (std::size_t index = 0; index < trials.size(); index++) {
            const Pass& pass = story.passes().at(index);
            const auto shown = [&](const Access& access) { return essential(access, pass.now); };
            ASSERT_EQ(each(trials.at(index).accesses, shown), each(pass.accesses, shown)) << index;
        }
    }
};

TEST_P(OtherValues, ChangeNothingInTheStory) { expect_same_passes(&Story::tell); }

TEST_P(OtherValues, ChangeNothingAfterALostTimer) { expect_same_passes(&Story::lose_timer); }

// Not 10 ms and more into the past: a sweep that is so late leaves the next one due as well.
// To an exploration this is the next step, in which the time runs out again.
INSTANTIATE_TEST_SUITE_P(VaryingWords, OtherValues,
                         testing::Values(-9'000, -100, -1, 1, 100, 9'000, 30'000));

// The story again and again. After some rounds only listed words take new values.
TEST(VaryingWords, AreTheOnlyOnesThatNeverRepeat) {
    constexpr int rounds = 8;
    Story story({});
    std::map<std::uint32_t, std::set<std::uint32_t>> known;
    std::set<std::uint32_t> varying;
    std::size_t seen = 0;
    for (int round = 0; round < 2 * rounds; round++) {
        story.tell();
        for (; seen < story.passes().size(); seen++) {
            const Words& state = story.passes().at(seen).state;
            for (std::uint32_t word = 0; word < state.size(); word++) {
                if (known[word].insert(state.at(word)).second && round >= rounds) {
                    varying.insert(word * 4);
                }
            }
        }
    }
    EXPECT_EQ(varying, listed_offsets());
}

}  // namespace
