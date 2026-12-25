#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "exchange.hpp"
#include "generator.hpp"
#include "host/checks/check.hpp"
#include "host/checks/spec.hpp"
#include "host/checks/suite.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/settings.h"
#include "script.hpp"
#include "tests/directed/stimuli.hpp"
#include "tests/directed/traffic.hpp"

// The checks of stage 2 on records that are written by hand: each record that must pass
// is the neighbor of those that must fail.
namespace {

using directed::add_vlan;
using directed::kBroadcast;
using directed::plain_frame;
using nic::checks::CheckId;
using script::Exchange;

constexpr std::uint32_t kVlanAdd = 0x0200;  // command 0, class 2
constexpr std::uint64_t kMillisecond = 1'000'000;

/// VLAN_ADD 5 up to its trace record.
Exchange with_command() {
    Exchange x;
    x.post(add_vlan(5));
    x.take(kVlanAdd);
    return x;
}

TEST(Command, OkPasses) {
    Exchange x = with_command();
    x.execute();
    x.settle();
    x.close();
    x.expect_pass();
}

TEST(Command, ErrorPasses) {
    Exchange x;
    x.post(add_vlan(4096));
    x.take(kVlanAdd);
    x.done(0x00010001);
    x.trace(5, 1);
    x.end_pass();
    x.settle();
    x.close();
    x.expect_pass();
}

/// The command waits in step 4, then in step 5.
TEST(Command, BothWaitsPass) {
    Exchange x;
    x.hold(true);
    x.open_pass(EVENT_TABLE);
    x.read_table();
    x.end_pass();
    x.settle(false);
    x.post(add_vlan(5));
    x.take(kVlanAdd);
    x.read_table();
    x.end_pass();
    x.settle(false);
    x.start_frame(plain_frame(kBroadcast), kMillisecond);
    x.record().move_to(x.record().now_ns() + 1'000);
    x.hold(false);
    x.open_pass(EVENT_TABLE);
    x.read_table();
    x.read_slot();
    x.begin();
    x.edit(SET_VLAN, 0x20);
    x.commit();
    x.read_table();
    x.end_pass();
    x.record().begin_pass(0x10);
    x.record().clear(EVENT_TABLE);
    x.read_table();
    x.end_pass();
    x.settle(false);
    x.end_frame(0);
    x.open_pass(EVENT_TABLE);
    x.read_table();
    x.read_slot();
    x.done(1);
    x.trace(5, 0);
    x.end_pass();
    x.settle();
    x.close();
    x.expect_pass();
}

// CHK-ACK

TEST(AckCheck, FindsOkForAWrongCommand) {
    Exchange x;
    x.post(add_vlan(4096));
    x.take(kVlanAdd);
    x.expect_fail(CheckId::acknowledge, "CTL-15", x.done(1));
}

TEST(AckCheck, FindsErrorForARightCommand) {
    Exchange x = with_command();
    x.expect_fail(CheckId::acknowledge, "CTL-15", x.done(0x00010001));
}

TEST(AckCheck, FindsOkWithoutCommit) {
    Exchange x = with_command();
    x.expect_fail(CheckId::acknowledge, "CTL-02", x.done(1));
}

TEST(AckCheck, FindsAnAnswerWhileAFrameHoldsTheOldBank) {
    Exchange x = with_command();
    x.start_frame(plain_frame(kBroadcast), kMillisecond);
    x.read_table();
    x.begin();
    x.edit(SET_VLAN, 0x20);
    x.commit();
    x.expect_fail(CheckId::acknowledge, "CCX-06", x.done(1));
}

// CHK-BANK

TEST(BankCheck, FindsAWrongWord) {
    Exchange x = with_command();
    x.read_table();
    x.begin();
    x.edit(SET_VLAN, 0x40);
    x.commit();
    x.expect_fail(CheckId::bank, "CTL-15", x.done(1));
}

TEST(BankCheck, FindsACommitBeforeAnError) {
    Exchange x;
    x.post(add_vlan(4096));
    x.take(kVlanAdd);
    x.read_table();
    x.begin();
    x.commit();
    x.expect_fail(CheckId::bank, "CTL-01", x.done(0x00010001));
}

TEST(BankCheck, FindsASecondCommit) {
    Exchange x = with_command();
    x.read_table();
    x.begin();
    x.edit(SET_VLAN, 0x20);
    x.commit();
    x.begin();
    x.commit();
    x.expect_fail(CheckId::bank, "CTL-15", x.done(1));
}

TEST(BankCheck, FindsAValueThatNoCommandAllows) {
    Exchange x = with_command();
    x.read_table();
    x.begin();
    x.edit(SET_VLAN, 0x20);
    x.edit(SET_PAIRS, 9);
    x.commit();
    x.expect_fail(CheckId::bank, "CTL-15", x.done(1));
}

/// Words that are no setting may have any value.
TEST(BankCheck, IgnoresUnusedEntries) {
    Exchange x = with_command();
    x.read_table();
    x.begin();
    x.edit(SET_VLAN, 0x20);
    x.edit(SET_UNICAST, 0xDEADBEEF);
    x.edit(SET_RSS_TABLE, 0xFFFFFFFF);
    x.commit();
    x.done(1);
    x.trace(5, 0);
    x.end_pass();
    x.settle();
    x.close();
    x.expect_pass();
}

// CHK-WINDOW

TEST(WindowCheck, FindsASecondRead) {
    Exchange x = with_command();
    x.expect_fail(CheckId::window, "CCX-01", x.read_window(0));
}

TEST(WindowCheck, AllowsTheSameWordOfTheNextCommand) {
    Exchange x = with_command();
    x.execute();
    x.settle();
    x.post(add_vlan(5));
    x.take(kVlanAdd);
    x.execute();
    x.settle();
    x.close();
    x.expect_pass();
}

// CHK-CLASS

TEST(ClassCheck, JudgesEachFrame) {
    const std::vector<std::uint8_t> to_other = plain_frame(directed::kA);
    for (const std::uint32_t outcome : {0x104U, 0U, 0x103U}) {
        Exchange x;
        x.start_frame(to_other, 0);
        const std::uint64_t end = x.end_frame(outcome);
        x.close();
        if (outcome == 0x104) {
            x.expect_pass();
        } else {
            x.expect_fail(CheckId::classifier, "RXC-01", end);
        }
    }
}

/// VLAN 5 comes into the filter during the classification.
TEST(ClassCheck, UsesTheBankOfTheStart) {
    const auto frame = directed::tagged(plain_frame(kBroadcast), 5);
    for (const std::uint32_t outcome : {0x105U, 0U}) {
        Exchange x = with_command();
        x.start_frame(frame, kMillisecond);
        x.read_table();
        x.begin();
        x.edit(SET_VLAN, 0x20);
        x.commit();
        x.read_table();
        x.end_pass();
        const std::uint64_t end = x.end_frame(outcome);
        if (outcome == 0x105) {
            // The rest of the command is not needed for this verdict.
            x.start_frame(frame, 0);
            x.end_frame(0);
            x.close();
            x.expect_pass();
        } else {
            x.expect_fail(CheckId::classifier, "RXC-01", end);
        }
    }
}

// Additions to the checks of stage 1

TEST(RegisterCheck2, FindsBeginWhileAnOldGenerationIsHeld) {
    Exchange x;
    x.hold(true);
    x.open_pass(EVENT_TABLE);
    x.read_table();
    x.end_pass();
    x.settle(false);
    x.post(add_vlan(5));
    x.take(kVlanAdd);
    x.read_table();
    x.expect_fail(CheckId::registers, "TBL-03", x.begin());
}

TEST(RegisterCheck2, FindsATransactionThatOutlivesItsPass) {
    Exchange x = with_command();
    x.read_table();
    x.begin();
    x.edit(SET_VLAN, 0x20);
    x.record().feed();
    x.expect_fail(CheckId::registers, "TBL-04", x.record().add(nic::Observed::pass_end));
}

TEST(RegisterCheck2, FindsAWriteBehindTheLastEntry) {
    Exchange x = with_command();
    x.read_table();
    x.begin();
    x.expect_fail(CheckId::registers, "address map", x.record().write_at(SETTINGS_BASE + 0x580, 1));
}

TEST(RegisterCheck2, FindsAWrongWordOfTheWindow) {
    Exchange x;
    x.post(add_vlan(5));
    x.open_pass(EVENT_CTRL);
    x.read_slot();
    x.expect_fail(CheckId::registers, "command window",
                  x.record().read_at(COMMAND_BASE, 0x00060002));
}

/// Bits that the table of the window does not name read 0, in a setting and in a word
/// that is none.
TEST(RegisterCheck2, KnowsTheReservedBitsOfTheWindow) {
    constexpr std::uint32_t kAll = 0xFFFFFFFF;
    struct Case {
        std::uint32_t offset;
        std::uint32_t kept;
    };
    const std::vector<Case> cases = {
        {.offset = SET_RX_MODE, .kept = 0xF},        {.offset = SET_MAC_LOW, .kept = kAll},
        {.offset = SET_MAC_HIGH, .kept = 0xFFFF},    {.offset = SET_RSS, .kept = 0xFFFFFF01},
        {.offset = SET_HASH_TYPES, .kept = kAll},    {.offset = SET_UNICAST, .kept = kAll},
        {.offset = SET_UNICAST + 4, .kept = 0xFFFF}, {.offset = SET_MULTICAST + 4, .kept = 0xFFFF},
    };
    for (const Case& word : cases) {
        for (const std::uint32_t shown : {word.kept, word.kept ^ 0x80U, word.kept ^ 0x80000000U}) {
            Exchange x = with_command();
            script::Script& record = x.record();
            x.read_table();
            x.begin();
            record.write_at(SETTINGS_BASE + word.offset, kAll);
            const std::uint64_t read = record.read_at(SETTINGS_BASE + word.offset, shown);
            if (shown != word.kept) {
                x.expect_fail(CheckId::registers, "register contents", read);
                continue;
            }
            // Back to what the bank of this record has.
            record.write_at(SETTINGS_BASE + word.offset, x.word(word.offset));
            x.edit(SET_VLAN, 0x20);
            x.commit();
            x.read_table();
            x.done(1);
            x.trace(5, 0);
            x.end_pass();
            x.settle();
            x.close();
            x.expect_pass();
        }
    }
}

struct FrameEntry {
    nic::Observed kind;
    std::uint32_t frame;
};
constexpr FrameEntry kBegin0{.kind = nic::Observed::classify_begin, .frame = 0};
constexpr FrameEntry kEnd0{.kind = nic::Observed::classify_end, .frame = 0};
constexpr FrameEntry kBegin1{.kind = nic::Observed::classify_begin, .frame = 1};
constexpr FrameEntry kEnd1{.kind = nic::Observed::classify_end, .frame = 1};

/// The CPU waits. Frame 0 is sent first and takes no time. Frame 1 comes `ahead_ns`
/// earlier and ends at the same time. `entries` are those of that time. If `wrong` is
/// given, it is the first one that must fail.
void judge_one_time(std::uint64_t ahead_ns, const std::vector<FrameEntry>& entries,
                    std::optional<std::size_t> wrong) {
    Exchange x;
    script::Script& record = x.record();
    const std::uint64_t time_ns = record.now_ns() + kMillisecond;
    record.tell([time_ns, ahead_ns](nic::checks::Suite& suite) {
        suite.receive(plain_frame(kBroadcast), time_ns, 0);
        suite.receive(plain_frame(kBroadcast), time_ns - ahead_ns, ahead_ns);
    });
    if (ahead_ns != 0) {
        record.move_to(time_ns - ahead_ns);
        record.add(kBegin1.kind, kBegin1.frame);
    }
    record.move_to(time_ns);
    const std::uint64_t first = record.next_number();
    for (const FrameEntry& entry : entries) {
        record.add(entry.kind, entry.frame);
    }
    if (wrong) {
        x.expect_fail(CheckId::registers, "BEH-01", first + *wrong);
    } else {
        x.close();
        x.expect_pass();
    }
}

TEST(RegisterCheck2, EndsAFrameWithoutDurationBeforeTheNextOneStarts) {
    judge_one_time(0, {kBegin0, kEnd0, kBegin1, kEnd1}, std::nullopt);
    judge_one_time(0, {kBegin0, kBegin1, kEnd0, kEnd1}, 1);
    judge_one_time(0, {kBegin1, kEnd1, kBegin0, kEnd0}, 0);
}

TEST(RegisterCheck2, EndsAnEarlierFrameBeforeAnArrival) {
    judge_one_time(kMillisecond / 2, {kEnd1, kBegin0, kEnd0}, std::nullopt);
    judge_one_time(kMillisecond / 2, {kBegin0, kEnd0, kEnd1}, 0);
    judge_one_time(kMillisecond / 2, {kBegin0, kEnd1, kEnd0}, 0);
}

/// Frame 1 starts one access earlier and ends at the time of an access, when frame 0
/// arrives.
TEST(RegisterCheck2, PutsAnAccessBetweenTheEndAndTheArrival) {
    using nic::checks::spec::kAccessNs;
    enum class Late : std::uint8_t { nothing, end, access };
    for (const Late late : {Late::nothing, Late::end, Late::access}) {
        Exchange x = with_command();
        script::Script& record = x.record();
        const std::uint64_t time_ns = record.now_ns() + kAccessNs;
        record.tell([time_ns](nic::checks::Suite& suite) {
            suite.receive(plain_frame(kBroadcast), time_ns, 0);
            suite.receive(plain_frame(kBroadcast), time_ns - kAccessNs, kAccessNs);
        });
        record.read(REG_TBL_OLDEST, 0);
        record.at_last_access()->add(kBegin1.kind, kBegin1.frame);
        if (late == Late::end) {
            x.expect_fail(CheckId::registers, "BEH-01", record.read(REG_TBL_GEN, 0));
            continue;
        }
        record.add(kEnd1.kind, kEnd1.frame);
        if (late == Late::access) {
            record.add(kBegin0.kind, kBegin0.frame);
            record.add(kEnd0.kind, kEnd0.frame);
            x.expect_fail(CheckId::registers, "BEH-01", record.read(REG_TBL_GEN, 0));
            continue;
        }
        record.read(REG_TBL_GEN, 0);
        record.at_last_access()->add(kBegin0.kind, kBegin0.frame);
        record.at_last_access()->add(kEnd0.kind, kEnd0.frame);
        x.execute();
        x.settle();
        x.close();
        x.expect_pass();
    }
}

TEST(LoopCheck2, FindsAThirdPairOfReads) {
    Exchange x = with_command();
    x.record().read(REG_TBL_OLDEST, 0);
    x.record().read(REG_TBL_OLDEST, 0);
    x.record().read(REG_TBL_OLDEST, 0);
    x.record().read(REG_TBL_OLDEST, 0);
    x.expect_fail(CheckId::loop, "LOP-03", x.record().read(REG_TBL_OLDEST, 0));
}

TEST(LoopCheck2, FindsAnEditInAnotherPass) {
    Exchange x;
    x.hold(true);
    x.open_pass(EVENT_TABLE);
    x.read_table();
    x.end_pass();
    x.settle(false);
    x.post(add_vlan(5));
    x.take(kVlanAdd);
    x.read_table();
    x.end_pass();
    x.settle(false);
    // The command waits, and a CTRL pass goes on with it.
    x.record().pending(EVENT_CTRL);
    x.open_pass(EVENT_CTRL);
    x.read_slot();
    x.record().tell([](nic::checks::Suite& suite) { suite.hold_old_generation(false); });
    x.record().level(REG_TBL_OLDEST, 0);
    x.record().pending(EVENT_TABLE);
    x.expect_fail(CheckId::loop, "CCX-02", x.begin());
}

TEST(TraceCheck2, FindsTheWrongRecords) {
    Exchange wrong_code;
    wrong_code.post(add_vlan(5));
    wrong_code.open_pass(EVENT_CTRL);
    wrong_code.read_slot();
    wrong_code.read_window(0);
    wrong_code.expect_fail(CheckId::trace, "TRC-01", wrong_code.trace(4, 0x0002));

    Exchange wrong_status = with_command();
    wrong_status.read_table();
    wrong_status.begin();
    wrong_status.edit(SET_VLAN, 0x20);
    wrong_status.commit();
    wrong_status.read_table();
    wrong_status.done(1);
    wrong_status.expect_fail(CheckId::trace, "TRC-01", wrong_status.trace(5, 1));
}

TEST(HostCheck2, KnowsTheAddressOfTheActiveBank) {
    for (const std::uint32_t address : {0x43494E02U, 0x33221102U}) {
        Exchange x;
        const std::uint64_t entry = x.record().add(nic::Observed::config_read, 0, address);
        const std::vector<std::uint32_t> rest = {0x00010100, 4, 0xFFFFFFFF, 0x008028FF, 0x3F};
        for (std::uint32_t i = 0; i < rest.size(); ++i) {
            x.record().add(nic::Observed::config_read, 4 * (i + 1), rest[i]);
        }
        x.close();
        if (address == 0x43494E02) {
            x.expect_pass();
        } else {
            x.expect_fail(CheckId::host, "CTL-14", entry);
        }
    }
}

/// A firmware of stage 1 looks at the slot and never answers. The other checks see that
/// earlier, so they are left out.
TEST(TimeCheck2, FindsACommandThatIsTooLate) {
    constexpr std::uint64_t kPosted = 2 * kMillisecond;
    script::Generator g;
    g.clear_start();
    g.run_until(kPosted);
    g.record().tell([](nic::checks::Suite& suite) {
        suite.leave_out(CheckId::trace);
        suite.leave_out(CheckId::loop);
        suite.post_command(directed::kUnknownCommand, kPosted);
    });
    g.change(EVENT_CTRL);
    g.run_until(kPosted + (10 * kMillisecond));
    script::Setting setting;
    setting.stage = 2;
    const std::uint64_t late = g.record().next_number();
    script::Script in_time = g.record();
    in_time.close();
    script::expect_pass(in_time, setting);
    g.run_until(kPosted + (30 * kMillisecond));
    g.record().close();
    // The next entry comes with the next sweep.
    script::expect_fail(g.record(), CheckId::time, "CCX-04", late, setting);
}

TEST(RegisterCheck2, FindsALengthThatTheBenchDidNotTell) {
    // A command of 6 bytes in the slot, and the bench tells 4.
    Exchange x;
    x.record().tell([](nic::checks::Suite& suite) { suite.post_command(add_vlan(5), 1'001'000); });
    x.record().level(REG_CC_SEQ, 1);
    const std::uint64_t state = x.record().level(REG_CC_STATE, 0x00060001);
    x.expect_fail(CheckId::registers, "command slot", state);
}

/// Without this check a bench that tells nothing would leave the others silent.
TEST(HarnessCheck2, FindsWhatTheBenchDidNotTell) {
    Exchange no_command;
    no_command.record().level(REG_CC_SEQ, 1);
    const std::uint64_t state = no_command.record().level(REG_CC_STATE, 0x00040001);
    no_command.expect_fail(CheckId::harness, "record", state);

    Exchange no_frame;
    no_frame.expect_fail(CheckId::harness, "record",
                         no_frame.record().add(nic::Observed::classify_begin, 0, 0));

    // COMMIT without a look at the new bank.
    Exchange no_bank = with_command();
    no_bank.read_table();
    no_bank.begin();
    no_bank.record().write_at(std::uint32_t{SETTINGS_BASE} + SET_VLAN, 0x20);
    no_bank.record().write(REG_TBL_CTL, 2);
    no_bank.expect_fail(CheckId::harness, "record", no_bank.record().write(REG_CC_DONE, 1));
}

}  // namespace
