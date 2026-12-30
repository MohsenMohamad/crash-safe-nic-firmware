#include "host/checks/invariants.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "host/checks/bank.hpp"
#include "host/checks/spec.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/settings.h"
#include "interface/testbench.hpp"
#include "tests/directed/stimuli.hpp"
#include "tests/directed/traffic.hpp"

// INV-1 and INV-2 on paths that are written by hand, in the small profile with its five
// queues. tests/rehearsal shows that no path of a right card breaks them.
namespace {

using nic::Observed;
using nic::checks::BankWords;
using nic::checks::Invariants;
namespace spec = nic::checks::spec;

constexpr std::uint32_t kControl = 4;
constexpr std::size_t kBankWords = 0x580 / 4;

/// The words of a bank: the reset values, and what the arguments change.
BankWords bank(const std::map<std::uint32_t, std::uint32_t>& words = {}) {
    BankWords all(kBankWords);
    all[SET_PAIRS / 4] = 1;
    all[SET_MAC_LOW / 4] = 0x43494E02;
    all[SET_MAC_HIGH / 4] = 0x0100;
    for (const auto& [offset, value] : words) {
        all[offset / 4] = value;
    }
    return all;
}
const std::map<std::uint32_t, std::uint32_t> kVlan5 = {{SET_VLAN, 0x20}};
const std::map<std::uint32_t, std::uint32_t> kAddressA = {{SET_MAC_LOW, 0x33221102},
                                                          {SET_MAC_HIGH, 0x5544}};

/// One path. Each entry comes 100 ns behind the one before it, unless `at_once` says no.
class Path {
  public:
    Path() {
        level(REG_HOST_STATE, spec::kDriverOk);
        for (std::uint32_t queue = 0; queue <= kControl; ++queue) {
            command(queue, spec::kStartQueue);
        }
    }

    Path& entry(Observed kind, std::uint32_t address = 0, std::uint32_t value = 0,
                std::uint64_t guest = 0) {
        time_ns_ += 100;
        return at_once(kind, address, value, guest);
    }
    Path& at_once(Observed kind, std::uint32_t address = 0, std::uint32_t value = 0,
                  std::uint64_t guest = 0) {
        rules.observe({.number = number_++,
                       .time_ns = time_ns_,
                       .address = address,
                       .value = value,
                       .kind = kind,
                       .guest = guest});
        return *this;
    }
    Path& level(std::uint32_t offset, std::uint32_t value) {
        return entry(Observed::level, spec::reg(offset), value);
    }
    Path& write(std::uint32_t offset, std::uint32_t value) {
        return entry(Observed::write, spec::reg(offset), value);
    }
    Path& command(std::uint32_t number, std::uint32_t value) {
        return entry(Observed::write, spec::queue_reg(number, REG_Q_CMD), value);
    }
    Path& state(std::uint32_t queue, std::uint32_t value) {
        return entry(Observed::level, spec::queue_reg(queue, REG_Q_STATE), value);
    }
    Path& commit(const BankWords& words) {
        write(REG_TBL_CTL, 2);
        rules.show_bank(words);
        return *this;
    }
    Path& offer(const directed::Bytes& bytes) {
        rules.offer_command(bytes, directed::kAllFeatures);
        return *this;
    }
    /// The chain of the command begins, or ends in front of the driver.
    Path& fetch(std::uint32_t queue, std::uint64_t chain) {
        return entry(Observed::fetch, queue, 0, chain);
    }
    Path& returned(std::uint32_t queue, std::uint64_t chain) {
        return entry(Observed::used_index, queue, 1, chain);
    }
    /// ABORT and FORCE or RELEASE of every queue, which has nothing in flight.
    Path& reset() {
        level(REG_HOST_STATE, spec::kResetRequest);
        for (std::uint32_t queue = 0; queue <= kControl; ++queue) {
            command(queue, spec::kAbortQueue);
            state(queue, spec::kHalted);
            command(queue, spec::kReleaseQueue);
        }
        return *this;
    }
    /// The invariant that is broken, and the field. Empty if none is.
    [[nodiscard]] std::string verdict() {
        rules.finish(time_ns_ + 1);
        const auto& broken = rules.broken();
        return broken ? std::string{broken->invariant} + " " + broken->field : "";
    }

    Invariants rules{nic::Profile::small};

  private:
    std::uint64_t time_ns_ = 1'000;
    std::uint64_t number_ = 0;
};

// INV-1

class BehindAStop : public testing::TestWithParam<Observed> {};
INSTANTIATE_TEST_SUITE_P(Each, BehindAStop,
                         testing::Values(Observed::guest_write, Observed::used_element,
                                         Observed::used_index, Observed::notify));

TEST_P(BehindAStop, NothingReachesTheDriver) {
    const Observed kind = GetParam();
    Path halted;
    halted.fetch(1, 0).command(1, spec::kStopQueue).returned(1, 0).state(1, spec::kHalted);
    EXPECT_EQ(halted.verdict(), "");
    halted.entry(kind, 1, 1, 0);
    EXPECT_TRUE(halted.verdict().starts_with("INV-1 ")) << halted.verdict();

    Path forced;
    forced.command(1, spec::kStopQueue).command(1, spec::kAbortQueue);
    forced.command(1, spec::kForceQueue).entry(kind, 1, 1, 0);
    EXPECT_TRUE(forced.verdict().starts_with("INV-1 ")) << forced.verdict();
}

TEST_P(BehindAStop, TheTimeOfTheStopIsFree) {
    Path path;
    path.fetch(1, 0).command(1, spec::kStopQueue).state(1, spec::kHalted);
    path.at_once(GetParam(), 1, 1, 0);
    if (GetParam() != Observed::used_index) {
        path.at_once(Observed::used_index, 1, 1, 0);
    }
    EXPECT_EQ(path.verdict(), "");
}

TEST_P(BehindAStop, AnotherQueueAndALaterStart) {
    Path path;
    path.fetch(3, 0).state(1, spec::kHalted).entry(GetParam(), 3, 1, 0);
    path.command(1, spec::kResumeQueue).fetch(1, 1).entry(GetParam(), 1, 1, 1);
    EXPECT_EQ(path.verdict(), "");
}

TEST(Invariants, ARefusedCommandChangesNothing) {
    Path runs;
    runs.command(1, spec::kForceQueue)
        .at_once(Observed::refused, spec::queue_reg(1, REG_Q_CMD))
        .entry(Observed::notify, 1);
    EXPECT_EQ(runs.verdict(), "");
    Path stands;
    stands.state(1, spec::kHalted)
        .command(1, spec::kResumeQueue)
        .at_once(Observed::refused, spec::queue_reg(1, REG_Q_CMD), 11)
        .entry(Observed::notify, 1);
    EXPECT_EQ(stands.verdict(), "INV-1 notification of queue 1");
}

TEST(Invariants, NothingBehindAReset) {
    Path right;
    right.reset().commit(bank()).write(REG_RESET_DONE, 1);
    right.level(REG_HOST_STATE, spec::kDriverOk).entry(Observed::config_notify);
    EXPECT_EQ(right.verdict(), "");
    Path early;
    early.reset().commit(bank()).write(REG_RESET_DONE, 1).entry(Observed::config_notify);
    EXPECT_EQ(early.verdict(), "INV-1 notification of the configuration space");
    // A queue that nobody has stopped.
    Path running;
    running.level(REG_HOST_STATE, spec::kResetRequest).write(REG_RESET_DONE, 1);
    running.entry(Observed::notify, 2);
    EXPECT_EQ(running.verdict(), "INV-1 notification of queue 2");
}

// INV-2, chains

TEST(Invariants, EachChainEndsOnce) {
    Path right;
    right.fetch(1, 0).fetch(1, 1).returned(1, 0).entry(Observed::discard, 1, 0, 1);
    EXPECT_EQ(right.verdict(), "");
    Path returned = right;
    returned.returned(1, 0);
    EXPECT_EQ(returned.verdict(), "INV-2 chain 0 of queue 1");
    Path discarded = right;
    discarded.entry(Observed::discard, 1, 0, 1);
    EXPECT_EQ(discarded.verdict(), "INV-2 chain 1 of queue 1");
    Path both = right;
    both.entry(Observed::discard, 1, 0, 0);
    EXPECT_EQ(both.verdict(), "INV-2 chain 0 of queue 1");
    Path other;
    other.fetch(1, 0).returned(3, 0);
    EXPECT_EQ(other.verdict(), "INV-2 chain 0 of queue 3");
}

TEST(Invariants, NoChainIsLostAtAStop) {
    Path path;
    path.fetch(1, 7).command(1, spec::kAbortQueue).state(1, spec::kHalted);
    Path right = path;
    right.at_once(Observed::discard, 1, 0, 7);
    EXPECT_EQ(right.verdict(), "");
    EXPECT_EQ(path.verdict(), "INV-2 chains of queue 1 when it has stopped");
}

// INV-2, settings

TEST(Invariants, OldOrNewSettings) {
    Path path;
    path.offer(directed::add_vlan(5)).fetch(kControl, 0);
    Path old = path;
    EXPECT_EQ(old.commit(bank()).verdict(), "");
    Path right = path;
    EXPECT_EQ(right.commit(bank(kVlan5)).returned(kControl, 0).verdict(), "");
    // The old ones are gone with the end of the command.
    Path back = right;
    EXPECT_EQ(back.commit(bank()).verdict(), "INV-2 VLAN filter");
    Path other = path;
    EXPECT_EQ(other.commit(bank({{SET_VLAN, 0x40}})).verdict(), "INV-2 VLAN filter");
    Path both = path;
    EXPECT_EQ(both.commit(bank({{SET_VLAN, 0x20}, {SET_RX_MODE, 1}})).verdict(),
              "INV-2 promiscuous");
    // The driver sees an answer without an effect.
    Path none = path;
    EXPECT_EQ(none.returned(kControl, 0).verdict(), "INV-2 VLAN filter");
}

TEST(Invariants, ACommandThatRunsAgain) {
    // ABORT discards it behind its COMMIT, and RESUME fetches it once more.
    Path path;
    path.offer(directed::add_vlan(5)).fetch(kControl, 0).commit(bank(kVlan5));
    path.command(kControl, spec::kAbortQueue).entry(Observed::discard, kControl, 0, 0);
    path.state(kControl, spec::kHalted).command(kControl, spec::kResumeQueue);
    path.fetch(kControl, 1).commit(bank(kVlan5)).returned(kControl, 1);
    EXPECT_EQ(path.verdict(), "");
}

TEST(Invariants, ACommandThatIsRejected) {
    Path path;
    path.offer(directed::add_vlan(4'096)).offer(directed::add_vlan(5)).fetch(kControl, 0);
    Path right = path;
    right.returned(kControl, 0).fetch(kControl, 1).commit(bank(kVlan5)).returned(kControl, 1);
    EXPECT_EQ(right.verdict(), "");
    // The second command does not hold before the first one has ended.
    EXPECT_EQ(path.commit(bank(kVlan5)).verdict(), "INV-2 VLAN filter");
}

TEST(Invariants, ResetValuesOnlyInAReset) {
    Path before;
    before.offer(directed::set_address(directed::kA)).fetch(kControl, 0);
    before.commit(bank(kAddressA)).returned(kControl, 0);
    before.offer(directed::add_vlan(5)).fetch(kControl, 1);
    auto changed = kAddressA;
    changed[SET_VLAN] = 0x20;
    before.commit(bank(changed)).entry(Observed::used_index, kControl, 2, 1);
    ASSERT_EQ(before.verdict(), "");

    Path right = before;
    right.reset().commit(bank(kAddressA)).write(REG_RESET_DONE, 1);
    EXPECT_EQ(right.verdict(), "");
    Path early = before;
    EXPECT_EQ(early.commit(bank(kAddressA)).verdict(), "INV-2 VLAN filter");
    Path address = before;
    EXPECT_NE(address.reset().commit(bank()).verdict(), "");
    Path without = before;
    EXPECT_EQ(without.reset().write(REG_RESET_DONE, 1).verdict(), "INV-2 settings at RESET_DONE");
    // A command that was offered before the reset has no effect behind it.
    Path late = before;
    late.offer(directed::set_promiscuous(1)).reset().commit(bank(kAddressA));
    late.write(REG_RESET_DONE, 1).commit(bank({{SET_RX_MODE, 1}}));
    EXPECT_NE(late.verdict(), "");
}

TEST(Invariants, ABankWithAProblem) {
    Path path;
    EXPECT_TRUE(path.commit(bank({{SET_PAIRS, 9}})).verdict().starts_with("INV-2 "));
}

// The use

TEST(Invariants, ACommitThatNobodyShows) {
    Path path;
    path.write(REG_TBL_CTL, 2);
    EXPECT_TRUE(path.rules.wants_bank());
    path.entry(Observed::pass_end);
    EXPECT_EQ(path.verdict(), "HARNESS show_bank");
    Path unknown;
    unknown.fetch(kControl, 0).returned(kControl, 0);
    EXPECT_EQ(unknown.verdict(), "HARNESS used index of the control queue");
}

TEST(Invariants, ACopyIsAStateOfItsOwn) {
    Path path;
    path.offer(directed::add_vlan(5)).fetch(kControl, 0).fetch(1, 1);
    Path saved = path;
    path.commit(bank(kVlan5)).returned(kControl, 0).returned(1, 1);
    EXPECT_NE(path.rules.key(), saved.rules.key());
    // The other branch, and then the same steps as above.
    Path branch = saved;
    branch.state(1, spec::kHalted);
    EXPECT_NE(branch.verdict(), "");
    EXPECT_EQ(saved.verdict(), "");
    saved.commit(bank(kVlan5)).returned(kControl, 0).returned(1, 1);
    EXPECT_EQ(saved.verdict(), "");
    EXPECT_EQ(path.rules.key(), saved.rules.key());
}

TEST(Invariants, TheKeyForgetsNumbersAndTimes) {
    Path first;
    first.fetch(1, 0);
    Path second;
    second.fetch(1, 0).returned(1, 0).entry(Observed::pass_begin).fetch(1, 1);
    EXPECT_EQ(first.rules.key(), second.rules.key());
    second.fetch(1, 2);
    EXPECT_NE(first.rules.key(), second.rules.key());
}

TEST(Invariants, TheLineOfAReport) {
    Path path;
    path.state(1, spec::kHalted).entry(Observed::notify, 1);
    ASSERT_TRUE(path.rules.broken());
    EXPECT_EQ(
        to_string(*path.rules.broken()),
        "INV-1 | entry 7 at 1800 ns | notification of queue 1 | expected none behind its stop "
        "at 1700 ns | actual one");
}

// The facts for INV-3

/// Registers that a test writes.
class Registers final : public nic::Stimulus {
  public:
    std::map<std::uint32_t, std::uint32_t> values;

    void queue(std::uint32_t queue, std::uint32_t state, bool enabled) {
        const std::uint32_t base = REG_QUEUE_BASE + (queue * REG_QUEUE_STRIDE);
        values[base + REG_Q_STATE] = state;
        values[base + REG_Q_HOST] = enabled ? 1 : 0;
    }
    [[nodiscard]] std::uint32_t peek(std::uint32_t offset) const override {
        const auto found = values.find(offset);
        return found == values.end() ? 0 : found->second;
    }
    [[nodiscard]] std::uint64_t now_ns() const override { return 0; }
    void set_link(bool /*up*/, std::uint32_t /*rate_kbit*/) override {}
    void set_host_enable(std::uint32_t /*queue*/, bool /*enabled*/) override {}
    void set_driver_ok(std::uint64_t /*negotiated_features*/) override {}
    void request_reset() override {}
    void post_command(std::span<const std::uint8_t> /*bytes*/) override {}
    void post_request(std::span<const std::uint8_t> /*bytes*/) override {}
    void hold_old_generation(bool /*on*/) override {}
    void raise_event(std::uint32_t /*event*/) override {}
    void raise_queue(std::uint32_t /*queue*/) override {}
    void lose_next(std::uint32_t /*event*/) override {}
    void set_misuse(std::uint32_t /*bits*/) override {}
    void restart_cpu(std::uint32_t /*cause*/) override {}
};

struct Wanted {
    std::uint32_t host;
    std::uint32_t state;
    bool enabled;
    bool as_wanted;
};
class AsWanted : public testing::TestWithParam<Wanted> {};
INSTANTIATE_TEST_SUITE_P(Each, AsWanted,
                         testing::Values(Wanted{spec::kDriverOk, spec::kRun, true, true},
                                         Wanted{spec::kDriverOk, spec::kError, true, true},
                                         Wanted{spec::kDriverOk, spec::kHalted, true, false},
                                         Wanted{spec::kDriverOk, spec::kStopping, true, false},
                                         Wanted{spec::kDriverOk, spec::kDisabled, true, false},
                                         Wanted{spec::kDriverOk, spec::kRun, false, false},
                                         Wanted{spec::kDriverOk, spec::kError, false, false},
                                         Wanted{spec::kDriverOk, spec::kAborting, false, false},
                                         Wanted{spec::kDriverOk, spec::kHalted, false, true},
                                         Wanted{spec::kDriverOk, spec::kDisabled, false, true},
                                         Wanted{0, spec::kDisabled, true, true},
                                         Wanted{0, spec::kRun, true, false},
                                         Wanted{spec::kResetRequest, spec::kDisabled, false, false},
                                         Wanted{spec::kResetRequest, spec::kHalted, true, false}));
TEST_P(AsWanted, EachQueueDecides) {
    const Wanted& wanted = GetParam();
    Registers card;
    card.values[REG_HOST_STATE] = wanted.host;
    card.queue(3, wanted.state, wanted.enabled);
    EXPECT_EQ(Invariants::is_as_wanted(card, nic::Profile::small), wanted.as_wanted);
}

TEST(CommandWaits, OnlyWhileItsQueueCanServeIt) {
    Registers card;
    card.values[REG_HOST_STATE] = spec::kDriverOk;
    card.queue(kControl, spec::kRun, true);
    Path path;
    EXPECT_FALSE(path.rules.command_waits(card));
    path.offer(directed::add_vlan(5));
    EXPECT_TRUE(path.rules.command_waits(card));
    card.queue(kControl, spec::kHalted, true);
    EXPECT_TRUE(path.rules.command_waits(card));
    card.queue(kControl, spec::kHalted, false);
    EXPECT_FALSE(path.rules.command_waits(card));
    card.queue(kControl, spec::kError, true);
    EXPECT_FALSE(path.rules.command_waits(card));
    card.queue(kControl, spec::kRun, true);
    card.values[REG_HOST_STATE] = spec::kResetRequest;
    EXPECT_FALSE(path.rules.command_waits(card));
}

}  // namespace
