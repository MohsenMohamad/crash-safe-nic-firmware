#include "interface/settings.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "bench.hpp"
#include "driver.hpp"
#include "host/checks/journal.hpp"
#include "host/checks/spec.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"
#include "traffic.hpp"

// The change of the settings and the frames around it: W-SET-01 to W-SET-28 as far as
// stage 2 has them, and W-LOP-04.
namespace directed {
namespace {

namespace spec = nic::checks::spec;
using nic::checks::PassRecord;
using Outcomes = std::vector<std::uint32_t>;

constexpr std::uint64_t kStep = 100;  // 0.1 µs
constexpr std::uint64_t kHeld = 200 * kMicrosecond;

/// F3 with tag 5 to this address.
Bytes tagged_to(const Address& address) { return tagged(to(address, packet(Flow::f3)), 5); }

Bytes one_unicast(const Address& address) { return mac_table({address}, {}); }

/// Every entry is 0.
Bytes all_to_pair_0() {
    RssCommand fields;
    fields.entry = [](std::uint32_t) { return 0; };
    return rss_config(fields);
}

nic::PowerOn with_generation(std::uint32_t value) {
    nic::PowerOn options;
    options.tbl_gen = value;
    return options;
}

std::optional<std::uint32_t> table_value(const Driver& driver, std::uint32_t offset) {
    return driver.bench().value(spec::reg(offset));
}

/// The passes of the first start that wrote this value to this register.
std::vector<PassRecord> passes_with(const Bench& bench, std::uint32_t offset, std::uint32_t value) {
    std::vector<PassRecord> found;
    for (const PassRecord& pass : bench.start().passes) {
        if (std::ranges::contains(pass.written(spec::reg(offset)), value)) {
            found.push_back(pass);
        }
    }
    return found;
}

/// Whether the pass writes only clears and WDOG_FEED.
bool only_serves(const PassRecord& pass) {
    return std::ranges::all_of(pass.accesses, [](const nic::checks::Access& access) {
        return !access.write || access.address == spec::reg(REG_EV_PENDING) ||
               access.address == spec::reg(REG_WDOG_FEED);
    });
}

/// By injection, or by a frame.
bool holds_old_generation(const Driver& driver) {
    return !driver.bench().suite().timeline().device.table_is_idle();
}

class W_SET_01 : public Row {
  protected:
    /// Frames to A and B before and after the COMMIT that replaces {A} by `list`.
    void expect(const Address& address, const Outcomes& outcomes) {
        const Aim aim{
            .setup = {}, .before = {add_vlan(5), one_unicast(kA)}, .command = one_unicast(address)};
        const std::uint64_t commit_ns = commit_time(aim);
        Driver driver;
        driver.prepare(aim.before);
        std::vector<std::uint64_t> numbers;
        for (const std::uint64_t arrival_ns : {commit_ns - kStep, commit_ns + kStep}) {
            for (const Address& destination : {kA, kB}) {
                numbers.push_back(driver.card().receive(tagged_to(destination), arrival_ns, 0));
            }
        }
        EXPECT_EQ(driver.command(aim.command), kOk);
        Outcomes seen;
        for (const std::uint64_t number : numbers) {
            seen.push_back(driver.bench().outcome(number).value_or(0xFFFFFFFF));
        }
        EXPECT_EQ(seen, outcomes);
        trigger(driver.bench().committed_at(commit_ns), "COMMIT between the frames");
        driver.finish();
    }
};

TEST_F(W_SET_01, OtherAddress) { expect(kB, {0, kMode, kMode, 0}); }
TEST_F(W_SET_01, NeighborSameAddress) { expect(kA, {0, kMode, 0, kMode}); }

class W_SET_02 : public Row {
  protected:
    void expect(std::uint64_t ahead_ns, std::uint32_t outcome) {
        const Aim aim{.setup = {}, .before = {}, .command = set_promiscuous(1)};
        const std::uint64_t commit_ns = commit_time(aim);
        Driver driver;
        const std::uint64_t number =
            driver.card().receive(to(kA, packet(Flow::f3)), commit_ns - ahead_ns, 0);
        EXPECT_EQ(driver.command(aim.command), kOk);
        EXPECT_EQ(driver.bench().outcome(number), outcome);
        trigger(driver.bench().committed_at(commit_ns), "COMMIT at the planned time");
        driver.finish();
    }
};

TEST_F(W_SET_02, SameTime) { expect(0, 0); }
TEST_F(W_SET_02, NeighborBetweenTwoAccesses) { expect(kStep / 2, kMode); }

class W_SET_11 : public Row {
  protected:
    void expect(const Bytes& frame, const Outcomes& outcomes) {
        Driver driver;
        Outcomes seen = driver.frames({to(kBroadcast, frame), to(kFactory, frame)});
        driver.prepare({set_promiscuous(1)});
        seen.push_back(driver.frame(to(kA, frame)));
        EXPECT_EQ(seen, outcomes);
        trigger(seen.size() == 3, "three frames ended");
        driver.finish();
    }
};

TEST_F(W_SET_11, EmptyFilter) { expect(tagged(plain_frame(kFactory), 7), {kVlan, kVlan, 0}); }
TEST_F(W_SET_11, NeighborWithoutTag) { expect(plain_frame(kFactory), {0, 0, 0}); }

class W_SET_12 : public Row {
  protected:
    /// A tag with each of these values, while 7 and 4,095 are in the filter.
    void expect(std::initializer_list<std::uint16_t> controls, std::uint32_t outcome) {
        Driver driver;
        driver.prepare({add_vlan(7), add_vlan(4'095)});
        for (const std::uint16_t control : controls) {
            EXPECT_EQ(driver.frame(tagged(plain_frame(kFactory), control)), outcome) << control;
        }
        trigger(driver.bench().commands() == 2, "both commands were in the slot");
        driver.finish();
    }
};

/// The four bits above the identifier, one by one and together.
TEST_F(W_SET_12, OnlyTwelveBitsCount) {
    expect({0x1007, 0x2007, 0x4007, 0x8007, 0xE007, 0xF007, 0x0FFF, 0xFFFF}, 0);
}
/// Next to the identifier, and one of its upper bits set or clear.
TEST_F(W_SET_12, NeighborOtherIdentifier) {
    expect({0x1008, 0xE008, 0x0027, 0x0107, 0x0807, 0x0FFE, 0x07FF}, kVlan);
}

class W_SET_13 : public Row {
  protected:
    void expect(const Address& destination, const Outcomes& outcomes) {
        Driver driver;
        const Bytes frame = plain_frame(destination);
        Outcomes seen = {driver.frame(frame)};
        driver.prepare({set_all_multicast(1)});
        seen.push_back(driver.frame(frame));
        driver.prepare({set_all_multicast(0), mac_table(0, 33)});
        seen.push_back(driver.frame(frame));
        driver.prepare({mac_table(17, 0)});
        seen.push_back(driver.frame(frame));
        EXPECT_EQ(seen, outcomes);
        trigger(driver.bench().commands() == 4, "four commands were in the slot");
        driver.finish();
    }
};

TEST_F(W_SET_13, Multicast) { expect(multicast(0), {kMode, 0, 0, kMode}); }
TEST_F(W_SET_13, NeighborBroadcast) { expect(kBroadcast, {0, 0, 0, 0}); }

class W_SET_14 : public Row {
  protected:
    void expect(std::uint64_t features, std::uint32_t outcome) {
        Driver driver{{.features = features, .options = {}}};
        EXPECT_EQ(driver.frame(tagged(plain_frame(kFactory), 7)), outcome);
        trigger(driver.bench().commands() == 0, "no command has filled the filter");
        driver.finish();
    }
};

TEST_F(W_SET_14, WithoutCtrlVlan) { expect(without_feature(19), 0); }
TEST_F(W_SET_14, NeighborAllFeatures) { expect(kAllFeatures, kVlan); }

class W_SET_18 : public Row {};

TEST_F(W_SET_18, LargestEditInOnePass) {
    Driver driver;
    driver.expect_accepted(mac_table(16, 32), "298 bytes");
    trigger(driver.bench().commands() == 1, "the command was in the slot");
    const auto begins = passes_with(driver.bench(), REG_TBL_CTL, 1);
    const auto commits = passes_with(driver.bench(), REG_TBL_CTL, 2);
    ASSERT_EQ(begins.size(), 1U);
    ASSERT_EQ(commits.size(), 1U);
    EXPECT_EQ(begins[0].run, commits[0].run);
    EXPECT_LE(begins[0].accesses.size(), 256U);
    driver.finish();
}

TEST_F(W_SET_18, NeighborUnknownCommand) {
    Driver driver;
    driver.expect_rejected({0xFF, 0xFF}, "255/255");
    EXPECT_TRUE(passes_with(driver.bench(), REG_TBL_CTL, 1).empty());
    trigger(driver.bench().commands() == 1, "the command was in the slot");
    driver.finish();
}

class W_SET_19 : public Row {
  protected:
    void expect(const std::vector<Bytes>& behind_the_source, std::uint32_t outcome) {
        Driver driver;
        for (const Bytes& rest : behind_the_source) {
            EXPECT_EQ(driver.frame(raw_frame(kBroadcast, rest)), outcome) << rest.size();
        }
        trigger(driver.bench().commands() == 0, "no command has filled the filter");
        driver.finish();
    }
};

TEST_F(W_SET_19, TooShortForATag) { expect({from_hex("81 00"), from_hex("81 00 00 07 08")}, 0); }
TEST_F(W_SET_19, NeighborEighteenBytes) { expect({from_hex("81 00 00 07 08 00")}, kVlan); }

class W_SET_21 : public Row {
  protected:
    static Aim aim() { return {.setup = {}, .before = {rss_config()}, .command = all_to_pair_0()}; }
    /// The TABLE event of the next COMMIT is lost.
    static void lose_at_commit(Bench& bench) {
        bench.on_before = [&bench](const nic::Access& access) {
            if (access.write && access.address == spec::reg(REG_TBL_CTL) && access.value == 2) {
                bench.machine().lose_next(EVENT_TABLE);
                bench.on_before = nullptr;
            }
        };
    }
};

TEST_F(W_SET_21, FrameHoldsTheOldBank) {
    const std::uint64_t commit_ns = commit_time(aim());
    Driver driver;
    driver.prepare(aim().before);
    const std::uint64_t number = driver.card().receive(packet(Flow::f3), commit_ns - kStep, kHeld);
    driver.card().post_command(aim().command);
    driver.card().run_until(commit_ns - kStep + kHeld - kMicrosecond);
    trigger(driver.bench().committed_at(commit_ns), "COMMIT while the frame is classified");
    EXPECT_EQ(table_value(driver, REG_TBL_OLDEST), 1U);
    EXPECT_EQ(table_value(driver, REG_TBL_GEN), 2U);
    EXPECT_EQ(driver.bench().answers().size(), 1U) << "CC_DONE before the end of the frame";
    driver.bench().drain();
    driver.run_for(10 * kMicrosecond);
    driver.bench().drain();
    EXPECT_EQ(driver.bench().outcome(number), 3U);
    EXPECT_EQ(driver.bench().answers(), (Outcomes{0x00000001, 0x00000002}));
    driver.finish();
}

/// The frame stays for 20 ms, and both events that tell its end are lost.
TEST_F(W_SET_21, LostEvents) {
    constexpr std::uint64_t kLong = 20 * kMillisecond;
    const std::uint64_t commit_ns = commit_time(aim());
    const std::uint64_t end_ns = commit_ns - kStep + kLong;
    Driver driver;
    Bench& bench = driver.bench();
    bench.suite().time().limit_lost_events(true);
    driver.prepare(aim().before);
    driver.card().allow_slow_dma();
    const std::uint64_t number = driver.card().receive(packet(Flow::f3), commit_ns - kStep, kLong);
    lose_at_commit(bench);
    driver.card().post_command(aim().command);
    driver.card().run_until(end_ns - kMillisecond);
    const std::uint64_t losses = bench.journal().losses();
    const std::uint64_t runs = bench.start().passes.back().run;
    const std::uint64_t sweeps = bench.journal().sweeps();
    EXPECT_EQ(losses, 1U);
    driver.card().lose_next(EVENT_TABLE);
    driver.card().run_until(end_ns + kMicrosecond);
    trigger(bench.committed_at(commit_ns) && bench.journal().losses() == 2,
            "both events were lost");
    EXPECT_GE(sweeps, 1U);
    EXPECT_EQ(bench.answers().size(), 1U) << "CC_DONE before the end of the frame";
    for (const PassRecord& pass : bench.start().passes) {
        // Nothing but the timer was served since the command.
        if (pass.run > 0 && pass.time.value_or(0) * 1'000ULL > commit_ns + kMillisecond) {
            EXPECT_EQ(pass.event, EVENT_TIMER) << "run " << pass.run << " of " << runs;
        }
    }
    driver.card().run_until(end_ns + (15 * kMillisecond));
    EXPECT_EQ(bench.outcome(number), 3U);
    EXPECT_EQ(bench.answers(), (Outcomes{0x00000001, 0x00000002}));
    // CHK-TIME sees a limit when something follows it.
    driver.run_for(kMillisecond);
    driver.finish();
}

/// The frame ends before the next sweep, so no pass has seen the old generation after
/// the COMMIT.
TEST_F(W_SET_21, LostEventsBetweenTwoSweeps) {
    const std::uint64_t commit_ns = commit_time(aim());
    const std::uint64_t end_ns = commit_ns - kStep + kHeld;
    Driver driver;
    Bench& bench = driver.bench();
    bench.suite().time().limit_lost_events(true);
    driver.prepare(aim().before);
    const std::uint64_t number = driver.card().receive(packet(Flow::f3), commit_ns - kStep, kHeld);
    lose_at_commit(bench);
    driver.card().post_command(aim().command);
    driver.card().run_until(end_ns - kMicrosecond);
    driver.card().lose_next(EVENT_TABLE);
    driver.card().run_until(end_ns + kMicrosecond);
    trigger(bench.committed_at(commit_ns) && bench.journal().losses() == 2 &&
                bench.journal().sweeps() == 0,
            "both events were lost between two sweeps");
    EXPECT_EQ(bench.answers().size(), 1U) << "CC_DONE without an event";
    driver.card().run_until(end_ns + (15 * kMillisecond));
    EXPECT_EQ(bench.outcome(number), 3U);
    EXPECT_EQ(bench.answers(), (Outcomes{0x00000001, 0x00000002}));
    // CHK-TIME sees a limit when something follows it.
    driver.run_for(kMillisecond);
    driver.finish();
}

TEST_F(W_SET_21, NeighborFrameAfterCommit) {
    const std::uint64_t commit_ns = commit_time(aim());
    Driver driver;
    driver.prepare(aim().before);
    const std::uint64_t number = driver.card().receive(packet(Flow::f3), commit_ns + kStep, kHeld);
    EXPECT_EQ(driver.command(aim().command), kOk);
    driver.run_for(2 * kHeld);
    EXPECT_EQ(driver.bench().outcome(number), 0U);
    trigger(driver.bench().committed_at(commit_ns), "COMMIT before the frame");
    const auto commits = passes_with(driver.bench(), REG_TBL_CTL, 2);
    ASSERT_EQ(commits.size(), 2U);
    EXPECT_EQ(commits.back().written(spec::reg(REG_CC_DONE)), (Outcomes{0x00000002}));
    driver.finish();
}

class W_SET_22 : public Row {};

TEST_F(W_SET_22, WaitsForTheOldGeneration) {
    Driver driver;
    Bench& bench = driver.bench();
    driver.card().hold_old_generation(true);
    driver.card().post_command(add_vlan(5));
    driver.run_for(500 * kMicrosecond);
    driver.card().set_link(false, 0);
    driver.run_for(500 * kMicrosecond);
    trigger(bench.commands() == 1 && holds_old_generation(driver),
            "a command while an old generation is held");
    EXPECT_TRUE(bench.answers().empty()) << "the command waits";
    EXPECT_TRUE(passes_with(bench, REG_TBL_CTL, 1).empty()) << "BEGIN while a generation is held";
    EXPECT_EQ(bench.start().passes.back().event, std::nullopt);
    EXPECT_EQ(passes_with(bench, REG_HOST_STATUS, 0).size(), 1U) << "the change of the link";
    driver.card().hold_old_generation(false);
    bench.drain();
    const auto begins = passes_with(bench, REG_TBL_CTL, 1);
    const auto commits = passes_with(bench, REG_TBL_CTL, 2);
    ASSERT_EQ(begins.size(), 1U);
    ASSERT_EQ(commits.size(), 1U);
    EXPECT_EQ(begins[0].event, EVENT_TABLE);
    EXPECT_EQ(commits[0].written(spec::reg(REG_CC_DONE)), (Outcomes{0x00000001}));
    EXPECT_EQ(table_value(driver, REG_ERR_STICKY), 0U);
    driver.finish();
}

TEST_F(W_SET_22, NeighborNothingHeld) {
    Driver driver;
    driver.expect_accepted(add_vlan(5), "VLAN 5");
    trigger(driver.bench().commands() == 1, "the command was in the slot");
    const auto begins = passes_with(driver.bench(), REG_TBL_CTL, 1);
    ASSERT_EQ(begins.size(), 1U);
    EXPECT_EQ(begins[0].event, EVENT_CTRL);
    driver.finish();
}

class W_SET_23 : public Row {
  protected:
    void expect(std::uint32_t before, std::uint32_t after) {
        const Aim aim{
            .setup = {.options = with_generation(before)}, .before = {}, .command = add_vlan(5)};
        const std::uint64_t commit_ns = commit_time(aim);
        Driver driver{aim.setup};
        (void)driver.card().receive(plain_frame(kBroadcast), commit_ns - kStep, kHeld);
        driver.card().post_command(aim.command);
        driver.card().run_until(commit_ns - kStep + kHeld - kMicrosecond);
        trigger(driver.bench().committed_at(commit_ns), "COMMIT while the frame is classified");
        EXPECT_EQ(table_value(driver, REG_TBL_GEN), after);
        EXPECT_EQ(table_value(driver, REG_TBL_OLDEST), before);
        EXPECT_TRUE(driver.bench().answers().empty()) << "CC_DONE before the end of the frame";
        driver.run_for(20 * kMicrosecond);
        EXPECT_EQ(driver.bench().answers(), (Outcomes{0x00000001}));
        driver.finish();
    }
};

TEST_F(W_SET_23, GenerationWraps) { expect(0xFFFFFFFF, 0); }
TEST_F(W_SET_23, NeighborWithoutWrap) { expect(6, 7); }

class W_SET_24 : public Row {
  protected:
    /// CTRL and TABLE are raised while the command waits. Both passes only serve.
    void raise_both(Driver& driver) {
        const Bench& bench = driver.bench();
        const std::size_t before = bench.start().passes.size();
        for (const std::uint32_t event : {EVENT_CTRL, EVENT_TABLE}) {
            driver.run_for(20 * kMicrosecond);
            driver.card().raise_event(event);
        }
        driver.run_for(20 * kMicrosecond);
        std::vector<std::uint32_t> served;
        for (std::size_t i = before; i < bench.start().passes.size(); ++i) {
            const PassRecord& pass = bench.start().passes[i];
            if (pass.event) {
                served.push_back(*pass.event);
                EXPECT_TRUE(only_serves(pass)) << "run " << pass.run;
            }
        }
        EXPECT_EQ(served, (Outcomes{EVENT_CTRL, EVENT_TABLE}));
        EXPECT_TRUE(bench.answers().empty()) << "the command waits";
        trigger(bench.commands() == 1 && holds_old_generation(driver),
                "both events were raised while an old generation is held");
    }
    static void expect_one_execution(Driver& driver) {
        EXPECT_EQ(driver.bench().commits().size(), 1U);
        EXPECT_EQ(driver.bench().answers(), (Outcomes{0x00000001}));
        driver.finish();
    }
};

TEST_F(W_SET_24, WaitsBeforeBegin) {
    Driver driver;
    driver.card().hold_old_generation(true);
    driver.card().post_command(add_vlan(5));
    driver.run_for(20 * kMicrosecond);
    raise_both(driver);
    driver.card().hold_old_generation(false);
    driver.bench().drain();
    expect_one_execution(driver);
}

TEST_F(W_SET_24, WaitsAfterCommit) {
    const std::uint64_t commit_ns =
        commit_time({.setup = {}, .before = {}, .command = add_vlan(5)});
    Driver driver;
    (void)driver.card().receive(plain_frame(kBroadcast), commit_ns - kStep, kHeld);
    driver.card().post_command(add_vlan(5));
    driver.card().run_until(commit_ns + (20 * kMicrosecond));
    raise_both(driver);
    driver.card().run_until(commit_ns + kHeld + (20 * kMicrosecond));
    expect_one_execution(driver);
}

TEST_F(W_SET_24, NeighborNothingRaised) {
    Driver driver;
    driver.card().hold_old_generation(true);
    driver.card().post_command(add_vlan(5));
    driver.run_for(100 * kMicrosecond);
    trigger(driver.bench().commands() == 1 && holds_old_generation(driver),
            "a command while an old generation is held");
    EXPECT_TRUE(driver.bench().answers().empty()) << "the command waits";
    driver.card().hold_old_generation(false);
    driver.bench().drain();
    expect_one_execution(driver);
}

class W_SET_25 : public Row {
  protected:
    void expect(const Bytes& command, const Outcomes& while_held) {
        Driver driver;
        driver.card().hold_old_generation(true);
        driver.card().post_command(command);
        driver.run_for(100 * kMicrosecond);
        EXPECT_EQ(driver.bench().answers(), while_held);
        EXPECT_TRUE(passes_with(driver.bench(), REG_TBL_CTL, 1).empty());
        trigger(driver.bench().commands() == 1 && holds_old_generation(driver),
                "a command while an old generation is held");
        driver.card().hold_old_generation(false);
        driver.bench().drain();
        EXPECT_EQ(driver.bench().answers().size(), 1U);
        driver.finish();
    }
};

TEST_F(W_SET_25, ErrorDoesNotWait) { expect(from_hex("02 00 00 10"), {0x00010001}); }
TEST_F(W_SET_25, NeighborValidCommandWaits) { expect(add_vlan(5), {}); }

class W_SET_26 : public Row {
  protected:
    /// A broadcast frame with tag 7 for 200 µs, and a change `after_ns` behind its
    /// start or 100 ns ahead of it.
    void expect(const Driver::Setup& setup, bool during,
                const std::function<void(nic::Stimulus&)>& change, std::uint32_t outcome) {
        Driver driver{setup};
        const Bytes frame = tagged(plain_frame(kBroadcast), 7);
        const std::uint64_t start_ns = driver.card().now_ns() + kMicrosecond;
        const std::uint64_t number = driver.card().receive(frame, start_ns, kHeld);
        driver.card().run_until(during ? start_ns + (100 * kMicrosecond) : start_ns - kStep);
        change(driver.card());
        driver.card().run_until(start_ns + kHeld + kMicrosecond);
        EXPECT_EQ(driver.bench().outcome(number), outcome);
        trigger(driver.bench().outcome(number).has_value(), "the frame ended");
        driver.finish();
    }
    static void link_down(nic::Stimulus& card) { card.set_link(false, 0); }
    static void driver_ok(nic::Stimulus& card) { card.set_driver_ok(kAllFeatures); }
    static Driver::Setup without_driver() { return {.features = std::nullopt, .options = {}}; }
};

TEST_F(W_SET_26, LinkGoesDown) { expect(without_driver(), true, link_down, 0); }
TEST_F(W_SET_26, DriverStarts) { expect(without_driver(), true, driver_ok, 0); }
TEST_F(W_SET_26, NeighborLinkDownBefore) { expect(without_driver(), false, link_down, kLink); }
TEST_F(W_SET_26, NeighborDriverStartsBefore) { expect(without_driver(), false, driver_ok, kVlan); }

class W_SET_27 : public Row {
  protected:
    /// This many bytes to D, the others 0.
    static Bytes sized(std::size_t size) { return cut_to(to(kFactory, zeros(1'519)), size); }
};

TEST_F(W_SET_27, LengthsAndTheOrderOfTheConditions) {
    Driver driver;
    EXPECT_EQ(driver.frames({sized(0), sized(13), sized(14), sized(1'518), sized(1'519)}),
              (Outcomes{kLength, kLength, 0, 0, kLength}));
    driver.card().set_link(false, 0);
    EXPECT_EQ(driver.frames({sized(13), plain_frame(kA)}), (Outcomes{kLength, kLink}));
    driver.card().set_link(true, 10'000'000);
    EXPECT_EQ(driver.frame(tagged(plain_frame(kA), 7)), kMode);
    trigger(driver.bench().outcome(7).has_value(), "eight frames ended");
    driver.finish();
}

TEST_F(W_SET_27, NeighborOneCondition) {
    Driver driver;
    Outcomes seen = {driver.frame(sized(13))};
    driver.card().set_link(false, 0);
    seen.push_back(driver.frame(plain_frame(kFactory)));
    driver.card().set_link(true, 10'000'000);
    seen.push_back(driver.frame(plain_frame(kA)));
    seen.push_back(driver.frame(tagged(plain_frame(kFactory), 7)));
    EXPECT_EQ(seen, (Outcomes{kLength, kLink, kMode, kVlan}));
    trigger(driver.bench().outcome(3).has_value(), "four frames ended");
    driver.finish();
}

class W_LOP_04 : public Row {
  protected:
    /// The largest number of accesses in a pass. No register is read more than four
    /// times.
    static std::size_t largest_pass(const Bench& bench) {
        std::size_t largest = 0;
        for (const PassRecord& pass : bench.start().passes) {
            largest = std::max(largest, pass.accesses.size());
            std::map<std::uint32_t, int> reads;
            for (const auto& access : pass.accesses) {
                const bool is_register =
                    access.address >= REGISTER_BASE && access.address < SETTINGS_BASE;
                const bool free = access.address == spec::reg(REG_TIME_US) ||
                                  access.address == spec::reg(REG_EV_PENDING) ||
                                  access.address == spec::reg(REG_QUEUE_PENDING);
                if (!access.write && is_register && !free) {
                    EXPECT_LE(++reads[access.address], 4) << access.address;
                }
            }
        }
        return largest;
    }
};

TEST_F(W_LOP_04, LargestCommands) {
    for (const Bytes& command : {mac_table(16, 32), mac_table(50, 32), rss_config()}) {
        Driver driver;
        driver.expect_accepted(command, std::to_string(command.size()) + " bytes");
        EXPECT_LE(largest_pass(driver.bench()), 256U);
        trigger(driver.bench().commands() == 1, "the command was in the slot");
        driver.finish();
    }
}

TEST_F(W_LOP_04, NeighborEmptySlot) {
    Driver driver;
    driver.card().raise_event(EVENT_CTRL);
    driver.bench().drain();
    EXPECT_LE(largest_pass(driver.bench()), 256U);
    EXPECT_EQ(driver.bench().start().events(9, 100).back(), EVENT_CTRL);
    trigger(driver.bench().commands() == 0, "CTRL was raised for an empty slot");
    driver.finish();
}

}  // namespace
}  // namespace directed
