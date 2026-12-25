#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <string_view>
#include <vector>

#include "generator.hpp"
#include "host/checks/check.hpp"
#include "host/checks/restart_check.hpp"
#include "host/checks/spec.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "script.hpp"
#include "steps.hpp"

// CHK-RESTART: the writes of a start sequence, wrong hardware, and equal records.
namespace {

namespace spec = nic::checks::spec;
using nic::Observed;
using nic::checks::CheckId;
using script::expect_fail;
using script::expect_pass;
using script::first_pass;
using script::Generator;
using script::Script;
using script::Setting;
using script::start_steps;
using script::started;

void fails(Script& s, std::string_view rule, std::uint64_t entry, const Setting& setting = {}) {
    s.close();
    expect_fail(s, CheckId::restart, rule, entry, setting);
}

TEST(StartSequence, ChecksTheHardwareFirst) {
    // HW_CAPS, then HW_ID, is read behind the first write.
    for (const int late : {1, 0}) {
        auto steps = start_steps();
        std::rotate(steps.begin() + late, steps.begin() + late + 1, steps.begin() + 5);
        Script s = started(steps);
        first_pass(s);
        fails(s, "start step 1", 4);
    }
}

/// STA-01, and events, which only the loop clears.
TEST(StartSequence, WritesNothingElse) {
    for (const std::uint32_t offset :
         {std::uint32_t{REG_EV_PENDING}, std::uint32_t{REG_QUEUE_PENDING},
          std::uint32_t{REG_ERR_STICKY}, std::uint32_t{REG_CC_DONE}, std::uint32_t{REG_MB_DONE},
          std::uint32_t{REG_TBL_CTL}, 0x200U + REG_Q_CMD, 0x200U + REG_Q_RATE}) {
        auto steps = start_steps();
        steps.insert(std::prev(steps.end()),
                     {.address = spec::reg(offset), .value = 1, .write = true});
        Script s = started(steps);
        s.close();
        // The device may call the same write illegal, so only this check is asked.
        nic::checks::Suite suite{nic::Profile::primary, {}};
        suite.leave_out(CheckId::registers);
        for (const auto& entry : s.entries()) {
            suite.observe(entry);
        }
        const auto found = suite.violations();
        ASSERT_FALSE(found.empty()) << offset;
        EXPECT_EQ(name(found.front().check), name(CheckId::restart)) << offset;
        EXPECT_EQ(found.front().rule, "STA-01") << offset;
        EXPECT_EQ(found.front().entry, 15U) << offset;
    }
}

TEST(StartSequence, EndsReadyOnGoodHardware) {
    auto steps = start_steps();
    steps.back().value = 2;
    Script s = started(steps);
    const std::uint64_t bad = s.next_number() - 1;
    first_pass(s);
    fails(s, "start step 6", bad);
}

struct Wrong {
    Setting setting;
    std::uint32_t id;
    std::uint32_t caps;
};

std::vector<Wrong> wrong_hardware() {
    Setting id;
    id.options.hw_id = 0x4E494332;
    Setting version;
    version.options.interface_version = 2;
    return {{.setting = id, .id = 0x4E494332, .caps = 0x20100104},
            {.setting = version, .id = 0x4E494331, .caps = 0x20100204}};
}

Script identified(const Wrong& hardware) {
    Script s;
    s.start(0);
    s.read(REG_HW_ID, hardware.id);
    s.read(REG_HW_CAPS, hardware.caps);
    return s;
}

std::uint64_t feeding_pass(Script& s) {
    s.add(Observed::pass_begin);
    return s.end_pass();
}

TEST(WrongHardware, OnlyFeeds) {
    for (const Wrong& hardware : wrong_hardware()) {
        Script s = identified(hardware);
        s.write(REG_FW_STATE, 2);
        for (int i = 0; i < 20; ++i) {
            feeding_pass(s);
        }
        s.close();
        expect_pass(s, hardware.setting);
    }
}

TEST(WrongHardware, NothingElseHappens) {
    for (const Wrong& hardware : wrong_hardware()) {
        const auto fails_here = [&](Script& s, std::uint64_t entry) {
            fails(s, "start step 1", entry, hardware.setting);
        };
        Script ready = identified(hardware);
        const std::uint64_t one = ready.write(REG_FW_STATE, 1);
        feeding_pass(ready);
        fails_here(ready, one);

        Script offers = identified(hardware);
        const std::uint64_t offer = offers.write(REG_FEAT_OFFER_LOW, 0x00CF0020);
        fails_here(offers, offer);

        Script more = identified(hardware);
        more.write(REG_FW_STATE, 2);
        Script read = more;
        Script twice = more;
        Script silent = more;
        const std::uint64_t arm = more.write(REG_TIMER_CMP, 10'000);
        fails_here(more, arm);

        read.add(Observed::pass_begin);
        const std::uint64_t first = read.time();
        read.end_pass();
        fails_here(read, first);

        twice.add(Observed::pass_begin);
        twice.feed();
        const std::uint64_t second = twice.feed();
        twice.add(Observed::pass_end);
        fails_here(twice, second);

        silent.add(Observed::pass_begin);
        const std::uint64_t end = silent.add(Observed::pass_end);
        fails_here(silent, end);
    }
}

/// FW_STATE is missing. CHK-TIME sees that at the same entry by STA-02.
TEST(WrongHardware, FwStateIsWritten) {
    for (const Wrong& hardware : wrong_hardware()) {
        Script s = identified(hardware);
        const std::uint64_t begin = s.next_number();
        feeding_pass(s);
        s.close();
        nic::checks::Suite suite{nic::Profile::primary, hardware.setting.options};
        suite.leave_out(CheckId::time);
        for (const auto& entry : s.entries()) {
            suite.observe(entry);
        }
        ASSERT_EQ(suite.violations().size(), 1U) << suite.report();
        EXPECT_EQ(name(suite.violations().front().check), name(CheckId::restart));
        EXPECT_EQ(suite.violations().front().entry, begin);
    }
}

TEST(SameRecords, TheFirstDifferenceIsNamed) {
    Generator g;
    g.clear_start();
    g.record().close();
    const std::vector<nic::Observation>& one = g.record().entries();
    EXPECT_FALSE(nic::checks::first_difference(one, one));

    const auto differs = [&](auto change) {
        std::vector<nic::Observation> other = one;
        change(other);
        const auto found = nic::checks::first_difference(one, other);
        EXPECT_TRUE(found);
        EXPECT_EQ(found, nic::checks::first_difference(one, other));
        return found.value_or("");
    };
    using Entries = std::vector<nic::Observation>;
    const std::string_view at_40 = "entry 40: ";
    EXPECT_TRUE(differs([](Entries& e) { ++e.at(40).value; }).starts_with(at_40));
    EXPECT_TRUE(differs([](Entries& e) { ++e.at(40).address; }).starts_with(at_40));
    EXPECT_TRUE(differs([](Entries& e) { ++e.at(40).time_ns; }).starts_with(at_40));
    EXPECT_TRUE(differs([](Entries& e) { ++e.at(40).number; }).starts_with(at_40));
    EXPECT_TRUE(differs([](Entries& e) { e.at(40).kind = Observed::lost; }).starts_with(at_40));
    EXPECT_TRUE(differs([](Entries& e) { e.pop_back(); }).starts_with("one record has "));
}

}  // namespace
