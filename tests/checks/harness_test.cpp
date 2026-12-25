#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <vector>

#include "generator.hpp"
#include "host/checks/check.hpp"
#include "host/checks/record_check.hpp"
#include "host/checks/suite.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "script.hpp"

// CHK-HARNESS: an incomplete record is an error, whatever else it shows.
namespace {

using nic::Observed;
using nic::checks::CheckId;
using script::expect_fail;
using script::expect_pass;
using script::Generator;
using script::Script;

/// The start sequence and the first pass that docs/verification/stage-1.md lists as
/// *Clear start*, entry by entry.
TEST(Record, TheClearStartOfTheFrozenExpectations) {
    Script s;
    s.start(0);
    s.read(REG_HW_ID, 0x4E494331);
    s.read(REG_HW_CAPS, 0x20100104);
    s.time();
    s.read_at(0x40030FF8, 0x12345678);
    s.write_at(0x40030FFC, 0);
    s.write_at(0x40030FF8, 0x54524143);
    s.read(REG_START_CAUSE, 0);
    s.write_at(0x40031000, 0);
    s.write_at(0x40031004, 0x0000FF01);
    s.write_at(0x40030FFC, 1);
    s.write(REG_FEAT_OFFER_LOW, 0x00CF0020);
    s.write(REG_FEAT_OFFER_HIGH, 0x10200001);
    s.write(REG_TIMER_CMP, 10'000);
    s.write(REG_TIMER_ON, 1);
    s.write(REG_FW_STATE, 1);
    // Run 1, FATAL, at 1.5 us.
    s.begin_pass(0xDF);
    s.write(REG_EV_PENDING, 0x01);
    s.read(REG_ERR_STICKY, 0);
    s.write_at(0x40031008, 1);
    s.write_at(0x4003100C, 0x0000FF02);
    s.write_at(0x40030FFC, 2);
    s.end_pass();
    // Run 2, HOST.
    s.begin_pass(0xDE);
    s.write(REG_EV_PENDING, 0x02);
    s.read(REG_HOST_STATE, 0);
    s.write_at(0x40031010, 2);
    s.write_at(0x40031014, 0x0001FF02);
    s.write_at(0x40030FFC, 3);
    s.end_pass();
    // Run 3, QUEUE.
    s.begin_pass(0xDC);
    s.read(REG_QUEUE_PENDING, 0x1FF);
    s.write(REG_QUEUE_PENDING, 0x1FF);
    for (std::uint32_t queue = 0; queue < 9; ++queue) {
        s.read(0x200 + (queue * 0x40), 0);
        s.read(0x208 + (queue * 0x40), 0);
    }
    s.end_pass();
    // Run 4, CTRL.
    s.begin_pass(0xD8);
    s.write(REG_EV_PENDING, 0x08);
    s.read(REG_CC_STATE, 0);
    s.read(REG_CC_SEQ, 0);
    s.end_pass();
    // Run 5, TABLE.
    s.begin_pass(0xD0);
    s.write(REG_EV_PENDING, 0x10);
    s.read(REG_TBL_OLDEST, 0);
    s.read(REG_TBL_GEN, 0);
    s.end_pass();
    // Run 6, TIMER, which is software-pending only and finds nothing due.
    s.begin_pass(0xC0);
    s.write(REG_EV_PENDING, 0x20);
    s.write(REG_TIMER_CMP, 10'000);
    s.write(REG_TIMER_ON, 1);
    s.end_pass();
    // Run 7, MBOX.
    s.begin_pass(0xC0);
    s.write(REG_EV_PENDING, 0x40);
    s.read(REG_MB_STATE, 0);
    s.end_pass();
    // Run 8, LINK.
    s.begin_pass(0x80);
    const std::uint32_t run_8 = s.pass_time();
    s.write(REG_EV_PENDING, 0x80);
    s.read(REG_LINK_STATE, 1);
    s.read(REG_LINK_RATE, 10'000'000);
    s.write(REG_HOST_STATUS, 1);
    s.write_at(0x40031018, run_8);
    s.write_at(0x4003101C, 0x0007FF02);
    s.write_at(0x40030FFC, 4);
    s.end_pass();
    s.begin_pass(0x00);
    s.end_pass();
    s.add(Observed::wait_begin);
    s.close();
    expect_pass(s);

    // The generator writes the same record, so the other tests may start with it.
    Generator g;
    g.clear_start();
    g.record().close();
    ASSERT_EQ(g.record().entries().size(), s.entries().size());
    for (std::size_t i = 0; i < s.entries().size(); ++i) {
        EXPECT_EQ(g.record().entries().at(i).address, s.entries().at(i).address) << i;
        EXPECT_EQ(g.record().entries().at(i).value, s.entries().at(i).value) << i;
        EXPECT_EQ(g.record().entries().at(i).time_ns, s.entries().at(i).time_ns) << i;
    }
}

/// A closed record of a clear start and one HOST event.
Script complete() {
    Generator g;
    g.clear_start();
    g.raise(EVENT_HOST);
    g.settle();
    g.record().close();
    return g.record();
}

/// The last entry of this kind.
std::size_t last_of(const Script& s, Observed kind) {
    std::size_t found = 0;
    for (std::size_t i = 0; i < s.entries().size(); ++i) {
        found = s.entries().at(i).kind == kind ? i : found;
    }
    return found;
}

void erase(Script& s, std::size_t index) {
    s.entries().erase(s.entries().begin() + static_cast<std::ptrdiff_t>(index));
}

void renumber(Script& s) {
    std::uint64_t number = 0;
    for (nic::Observation& entry : s.entries()) {
        entry.number = number++;
    }
}

TEST(Record, ACompleteOnePasses) { expect_pass(complete()); }

TEST(Record, AMissingEntryIsAGapInTheNumbers) {
    Script s = complete();
    const std::size_t end = last_of(s, Observed::pass_end);
    erase(s, end);
    expect_fail(s, CheckId::harness, "record", end + 1);
}

TEST(Record, ARepeatedNumber) {
    Script s = complete();
    s.entries().at(20).number = 19;
    expect_fail(s, CheckId::harness, "record", 19);
}

TEST(Record, NotClosed) {
    Script s = complete();
    s.entries().pop_back();
    expect_fail(s, CheckId::harness, "record", s.entries().back().number);
}

TEST(Record, EntryAfterClosed) {
    Script s = complete();
    s.add(Observed::wait_end);
    expect_fail(s, CheckId::harness, "record", s.entries().back().number);
}

TEST(Record, WithoutTheFirstStart) {
    Script s = complete();
    erase(s, 0);
    renumber(s);
    expect_fail(s, CheckId::harness, "record", 0);
}

TEST(Record, Empty) { expect_fail(Script{}, CheckId::harness, "record", 0); }

TEST(Record, MissingPassEnd) {
    Script s = complete();
    const std::size_t end = last_of(s, Observed::pass_end);
    erase(s, end);
    renumber(s);
    // The wait begins in an open pass.
    expect_fail(s, CheckId::harness, "record", end);
}

TEST(Record, ClosedInAnOpenPass) {
    Generator g;
    g.clear_start();
    Script& s = g.record();
    g.raise(EVENT_HOST);
    s.wake(0x02);
    s.close();
    expect_fail(s, CheckId::harness, "record", s.entries().back().number);
}

TEST(Record, MissingWaitEnd) {
    Script s = complete();
    const std::size_t end = last_of(s, Observed::wait_end);
    erase(s, end);
    renumber(s);
    expect_fail(s, CheckId::harness, "record", end);
}

TEST(Record, AccessOutsideAPass) {
    Generator g;
    g.clear_start();
    const std::uint64_t bad = g.record().read(REG_HW_ID, 0x4E494331);
    g.record().close();
    expect_fail(g.record(), CheckId::harness, "record", bad);
}

/// One access is missing, and the numbers were given afterwards.
TEST(Record, AccessesThatAreNot100NsApart) {
    for (const std::uint64_t distance :
         {std::uint64_t{99}, std::uint64_t{101}, std::uint64_t{200}}) {
        Generator g;
        g.clear_start();
        Script& s = g.record();
        g.raise(EVENT_MBOX);
        s.wake(0x40);
        s.clear(EVENT_MBOX);
        s.move_to(s.now_ns() - 100 + distance);
        const std::uint64_t bad = s.read(REG_MB_STATE, 0);
        s.end_pass();
        s.close();
        expect_fail(s, CheckId::harness, "record", bad);
    }
}

TEST(Record, AGapInTheStartSequence) {
    Script s;
    s.start(0);
    s.read(REG_HW_ID, 0x4E494331);
    s.move_to(200);
    const std::uint64_t bad = s.read(REG_HW_CAPS, 0x20100104);
    s.close();
    expect_fail(s, CheckId::harness, "record", bad);
}

TEST(Record, TimeGoesBack) {
    Script s = complete();
    s.entries().back().time_ns -= 1;
    expect_fail(s, CheckId::harness, "record", s.entries().back().number);
}

TEST(Record, TheSchedulerCountsTheSameAccesses) {
    const Script s = complete();
    const auto judge = [&](const nic::checks::Tally& seen) {
        nic::checks::Suite suite{nic::Profile::primary, {}};
        for (const auto& entry : s.entries()) {
            suite.observe(entry);
        }
        suite.finish(seen);
        return suite.violations();
    };
    EXPECT_TRUE(judge(script::tally_of(s.entries())).empty());

    // One access less, one with another value, and two in another order.
    nic::checks::Tally less;
    nic::checks::Tally other_value;
    std::uint64_t accesses = 0;
    for (const auto& entry : s.entries()) {
        if (entry.kind != Observed::read && entry.kind != Observed::write) {
            continue;
        }
        const bool write = entry.kind == Observed::write;
        if (accesses++ != 0) {
            less.add(entry.address, entry.value, write);
        }
        other_value.add(entry.address, accesses == 5 ? entry.value + 1 : entry.value, write);
    }
    for (const auto& seen : {less, other_value, nic::checks::Tally{}}) {
        const auto found = judge(seen);
        ASSERT_EQ(found.size(), 1);
        EXPECT_EQ(found.front().check, CheckId::harness);
        EXPECT_EQ(found.front().field, "accesses seen by the scheduler");
    }
}

/// A device without firmware: the test makes the accesses, at any distance.
TEST(Record, DeviceWithoutFirmware) {
    const script::Setting setting{.options = {}, .cpu = nic::checks::Cpu::test};
    Script s;
    s.start(0);
    s.read(REG_HW_ID, 0x4E494331);
    s.move_to(5'000);
    s.read(REG_TIME_US, 5);
    Script marked = s;
    s.close();
    expect_pass(s, setting);

    const std::uint64_t mark = marked.add(Observed::pass_begin);
    marked.close();
    expect_fail(marked, CheckId::harness, "record", mark, setting);
}

TEST(Suite, NamesTheChecksThatJudgedNothing) {
    nic::checks::Suite suite{nic::Profile::primary, {}};
    EXPECT_EQ(suite.idle_checks({CheckId::loop, CheckId::trace}), "CHK-LOOP, CHK-TRACE");
    for (const auto& entry : complete().entries()) {
        suite.observe(entry);
    }
    EXPECT_EQ(suite.idle_checks({CheckId::harness, CheckId::registers, CheckId::loop, CheckId::time,
                                 CheckId::trace, CheckId::host, CheckId::restart}),
              "");
}

/// One check can be switched off, and the others go on. A record outside the judged
/// part is followed and not reported.
TEST(Suite, LeavesOutACheckOrAPart) {
    Script s = complete();
    s.entries().at(20).number = 19;
    s.entries().at(1).value = 0;  // HW_ID
    const auto count = [&](auto prepare) {
        nic::checks::Suite suite{nic::Profile::primary, {}};
        prepare(suite);
        for (const auto& entry : s.entries()) {
            suite.observe(entry);
        }
        return suite.violations().size();
    };
    EXPECT_EQ(count([](auto&) {}), 2);
    EXPECT_EQ(count([](auto& suite) { suite.leave_out(CheckId::registers); }), 1);
    EXPECT_EQ(count([](auto& suite) { suite.judge(false); }), 1);
}

TEST(Suite, AReportNamesRuleEntryExpectedAndActual) {
    Script s = complete();
    s.entries().at(1).value = 0;
    nic::checks::Suite suite{nic::Profile::primary, {}};
    for (const auto& entry : s.entries()) {
        suite.observe(entry);
    }
    EXPECT_EQ(suite.report(),
              "CHECK CHK-REG | register contents | entry 1 at 0 ns | read of 0x40000000 | "
              "expected 0x4e494331 | actual 0x00000000\n");
}

}  // namespace
