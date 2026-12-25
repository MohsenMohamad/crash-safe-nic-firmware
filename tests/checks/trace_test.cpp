#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <iterator>

#include "generator.hpp"
#include "host/checks/check.hpp"
#include "interface/registers.h"
#include "script.hpp"
#include "steps.hpp"

// CHK-TRACE: the records of docs/spec/management.md, their slots, and the count.
namespace {

using nic::checks::CheckId;
using script::expect_fail;
using script::expect_pass;
using script::first_pass;
using script::Generator;
using script::Script;
using script::start_steps;
using script::started;
using script::woken_by;
using script::write_to;

constexpr std::uint32_t kMagic = 0x40030FF8;
constexpr std::uint32_t kCount = 0x40030FFC;
constexpr std::uint32_t kSlot4 = 0x40031020;

void fails(Script& s, std::uint64_t entry) {
    s.close();
    expect_fail(s, CheckId::trace, "TRC-01", entry);
}

void passes(Script& s) {
    s.close();
    expect_pass(s);
}

/// Run 9 serves HOST and has read the level. Its record is number 4.
Script before_the_record() {
    Script s = woken_by({EVENT_HOST});
    s.clear(EVENT_HOST);
    s.read(REG_HOST_STATE, 0);
    return s;
}

TEST(TraceRecord, IsAsSpecified) {
    Script right = before_the_record();
    right.write_at(kSlot4, right.pass_time());
    right.write_at(kSlot4 + 4, 0x0001FF02);
    right.write_at(kCount, 5);
    right.end_pass();
    passes(right);

    // Code of the start, argument of LINK, queue byte 0, and a reversed byte order.
    for (const std::uint32_t wrong : {0x0001FF01U, 0x0007FF02U, 0x00010002U, 0x02FF0100U}) {
        Script s = before_the_record();
        s.write_at(kSlot4, s.pass_time());
        s.write_at(kSlot4 + 4, wrong);
        const std::uint64_t count = s.write_at(kCount, 5);
        s.end_pass();
        fails(s, count);
    }
    for (const int off : {-1, 1}) {
        Script s = before_the_record();
        s.write_at(kSlot4, s.pass_time() + static_cast<std::uint32_t>(off));
        s.write_at(kSlot4 + 4, 0x0001FF02);
        const std::uint64_t count = s.write_at(kCount, 5);
        s.end_pass();
        fails(s, count);
    }
}

TEST(TraceRecord, IsNotLeftOut) {
    Script none = before_the_record();
    const std::uint64_t end = none.end_pass();
    fails(none, end);

    Script uncounted = before_the_record();
    uncounted.write_at(kSlot4, uncounted.pass_time());
    uncounted.write_at(kSlot4 + 4, 0x0001FF02);
    const std::uint64_t uncounted_end = uncounted.end_pass();
    fails(uncounted, uncounted_end);

    auto steps = start_steps();
    const auto first = write_to(steps, 0x40031000);
    steps.erase(first, std::next(first, 3));
    Script start = started(steps);
    const std::uint64_t begin = start.next_number();
    first_pass(start);
    fails(start, begin);
}

TEST(TraceRecord, IsCompleteBeforeItCounts) {
    Script s = before_the_record();
    s.write_at(kSlot4, s.pass_time());
    const std::uint64_t early = s.write_at(kCount, 5);
    s.write_at(kSlot4 + 4, 0x0001FF02);
    s.end_pass();
    fails(s, early);
}

TEST(TraceRecord, GoesIntoTheNextSlot) {
    for (const std::uint32_t slot : {0x40031018U, 0x40031028U}) {
        Script s = before_the_record();
        const std::uint64_t bad = s.write_at(slot, s.pass_time());
        s.end_pass();
        fails(s, bad);
    }
}

TEST(TraceCount, GrowsByOne) {
    for (const std::uint32_t wrong : {4U, 6U, 0U}) {
        Script s = before_the_record();
        s.write_at(kSlot4, s.pass_time());
        s.write_at(kSlot4 + 4, 0x0001FF02);
        const std::uint64_t bad = s.write_at(kCount, wrong);
        s.end_pass();
        fails(s, bad);
    }
}

TEST(TraceRecord, NoneForTheOtherEvents) {
    Script s = woken_by({EVENT_MBOX});
    s.clear(EVENT_MBOX);
    s.read(REG_MB_STATE, 0);
    Script later = s;
    s.write_at(kSlot4, s.pass_time());
    s.write_at(kSlot4 + 4, 0x0006FF02);
    const std::uint64_t bad = s.write_at(kCount, 5);
    s.end_pass();
    fails(s, bad);

    // Codes 3 to 10 belong to later stages. Only their time is judged.
    later.write_at(kSlot4, later.pass_time());
    later.write_at(kSlot4 + 4, 0x00010103);
    later.write_at(kCount, 5);
    later.end_pass();
    passes(later);
}

TEST(TraceRecord, OneForEachPass) {
    Script s = before_the_record();
    std::uint64_t second = 0;
    for (std::uint32_t i = 0; i < 2; ++i) {
        s.write_at(kSlot4 + (8 * i), s.pass_time());
        s.write_at(kSlot4 + (8 * i) + 4, 0x0001FF02);
        second = s.write_at(kCount, 5 + i);
    }
    s.end_pass();
    fails(s, second);
}

TEST(TraceHeader, ARepairSetsTheCountFirst) {
    auto steps = start_steps();
    std::iter_swap(write_to(steps, kCount), write_to(steps, kMagic));
    // The magic is entry 5 now, behind the cpu_start and four reads.
    Script s = started(steps);
    first_pass(s);
    fails(s, 5);

    steps = start_steps();
    write_to(steps, kMagic)->value = 0x43415254;
    Script swapped = started(steps);
    first_pass(swapped);
    fails(swapped, 6);

    // Not repaired at all: the record comes without a valid header.
    steps = start_steps();
    steps.erase(write_to(steps, kCount));
    steps.erase(write_to(steps, kMagic));
    Script none = started(steps);
    first_pass(none);
    fails(none, 6);
}

/// A second start, whose sequence is written by hand up to the count.
TEST(TraceHeader, AValidOneIsKept) {
    Generator g;
    g.clear_start();
    Script s = g.record();
    s.start(2);
    s.read(REG_HW_ID, 0x4E494331);
    s.read(REG_HW_CAPS, 0x20100104);
    s.time();
    s.read_at(kMagic, 0x54524143);
    const std::uint64_t bad = s.write_at(kCount, 0);
    fails(s, bad);
}

TEST(TraceRecord, HoldsTheCauseOfTheStart) {
    auto steps = start_steps();
    write_to(steps, 0x40031004)->value = 0x0001FF01;
    Script s = started(steps);
    first_pass(s);
    // cpu_start is entry 0, and the count of record 0 is step 9.
    fails(s, 10);

    // The count of the clear start goes on, with cause 2 this time.
    Generator g;
    g.clear_start();
    g.start(2);
    g.settle();
    EXPECT_EQ(g.trace_count(), 8U);
    passes(g.record());
}

/// 252 HOST passes after the clear start fill the slots 4 to 255. The next record is
/// in slot 0.
TEST(TraceRecord, TheSlotsWrap) {
    Generator g;
    g.clear_start();
    for (int i = 0; i < 252; ++i) {
        g.raise(EVENT_HOST);
        g.settle();
    }
    ASSERT_EQ(g.trace_count(), 256U);
    g.raise(EVENT_HOST);
    Script s = g.record();
    g.settle();
    EXPECT_EQ(g.trace_count(), 257U);
    passes(g.record());

    s.wake(0x02);
    s.clear(EVENT_HOST);
    s.read(REG_HOST_STATE, 0);
    s.write_at(0x40031800, s.pass_time());
    s.write_at(0x40031804, 0x0001FF02);
    const std::uint64_t bad = s.write_at(kCount, 257);
    s.end_pass();
    fails(s, bad);
}

}  // namespace
