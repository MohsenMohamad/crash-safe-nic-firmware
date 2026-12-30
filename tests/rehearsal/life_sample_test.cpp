#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "edits.hpp"
#include "engine.hpp"
#include "host/checks/check.hpp"
#include "host/checks/invariants.hpp"
#include "host/checks/queue_coverage.hpp"
#include "host/checks/spec.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"
#include "play.hpp"
#include "ring_play.hpp"
#include "tests/directed/rings.hpp"
#include "tests/directed/traffic.hpp"

// Each rule of the checks for stopping, recovery, reset and shutdown fails when the card, the
// firmware, the bench or the record breaks it. The same play without a change passes.
namespace rehearsal {
namespace {

using directed::numbered_frame;
using nic::DmaStep;
using nic::NO_EFFECT;
using nic::checks::Violation;
namespace spec = nic::checks::spec;

constexpr std::uint64_t kStuck = nic::DmaTiming::STUCK;
constexpr std::uint64_t kMillisecond = 1'000'000;
constexpr std::uint32_t kData = static_cast<std::uint32_t>(DmaStep::data);
constexpr std::uint32_t kControl = 8;

RingPlay::Setup life(std::string_view defect, Edit tamper = nullptr) {
    return {.habits = {.defect = defect, .seed = 0, .part = 2}, .tamper = std::move(tamper)};
}

/// The play: queue 3 stops with a frame of 200 us, then the link falls. Queue 1 stops with a
/// stuck frame and starts again, and the frame ends late. At a reset a received frame and one
/// to send are on their way.
/// Chain 0 is that of queue 3, 1 that of queue 1, and 2 the same one again.
void play_life(RingPlay& play) {
    nic::checks::JudgedMachine& card = play.card();
    card.allow_slow_dma();
    play.latency().set(3, DmaStep::data, 200'000);
    play.transmit(3, numbered_frame(60, 3));
    play.run_for(10'000);
    card.set_host_enable(3, false);
    play.run_for(kMillisecond);
    card.set_host_enable(3, true);
    card.set_link(false, 0);
    play.run_for(kMillisecond);
    card.set_link(true, 10'000'000);
    play.latency().set(1, DmaStep::data, kStuck);
    play.transmit(1, numbered_frame(60, 1));
    play.run_for(10'000);
    card.set_host_enable(1, false);
    play.run_for(45 * kMillisecond);
    play.latency().clear();
    card.set_host_enable(1, true);
    play.run_for(kMillisecond);
    card.finish_dma(1, DmaStep::data);
    play.settle();
    play.latency().set(0, DmaStep::data, 200'000);
    play.latency().set(5, DmaStep::data, 200'000);
    card.receive(directed::plain_frame(directed::kFactory), card.now_ns() + 50, 200);
    play.transmit(5, numbered_frame(60, 5));
    play.run_for(10'000);
    play.restart_device();
    play.latency().clear();
    play.run_for(kMillisecond);
}

std::vector<Violation> violations_of(const RingPlay::Setup& setup) {
    RingPlay play{setup};
    play_life(play);
    play.card().expect_shutdown();
    return play.finish();
}

TEST(LifeSample, RightOnePasses) { EXPECT_EQ(lines_of(violations_of(life({}))), ""); }

/// What INV-1 and INV-2 say of the same play with a defect. Empty if they hold.
std::string broken_with(std::string_view defect) {
    nic::checks::Invariants invariants{nic::Profile::primary};
    RingPlay::Setup setup = life(defect);
    setup.invariants = &invariants;
    RingPlay play{setup};
    play_life(play);
    play.command(directed::set_promiscuous(1));
    play.restart_device();
    // The driver does not come back in time to hide a change of the link.
    play.card().set_link(false, 0);
    play.card().request_reset();
    play.card().set_link(true, 10'000'000);
    play.run_for(kMillisecond);
    (void)play.finish();
    const auto& broken = invariants.broken();
    return broken ? std::string{broken->invariant} + " " + broken->field : "";
}

TEST(LifeSample, InvariantsOfTheExplorer) {
    EXPECT_EQ(broken_with({}), "");
    EXPECT_EQ(broken_with("M-55"), "INV-1 notification of the configuration space");
    EXPECT_EQ(broken_with("no defaults"), "INV-2 settings at RESET_DONE");
    EXPECT_EQ(broken_with("silent discard"), "INV-2 chains of queue 1 when it has stopped");
}

/// The write of this command to a queue.
Target command(std::uint32_t queue, std::uint32_t value) {
    return at(Observed::write, spec::queue_reg(queue, REG_Q_CMD), value);
}
Target state(std::uint32_t queue, std::uint32_t value) {
    return at(Observed::level, spec::queue_reg(queue, REG_Q_STATE), value);
}
/// The host asks for a reset.
constexpr Target kResetSet{
    .kind = Observed::level, .address = spec::reg(REG_HOST_STATE), .value = spec::kResetRequest};

class LifeSamples : public testing::TestWithParam<Sample> {};

TEST_P(LifeSamples, IsFound) {
    const Sample& sample = GetParam();
    expect_found(violations_of(life(sample.defect, sample.tamper)), sample.check, sample.rule);
}

std::vector<Sample> card_samples() {
    const std::uint32_t state_of_3 = spec::queue_reg(3, REG_Q_STATE);
    const std::uint32_t state_of_5 = spec::queue_reg(5, REG_Q_STATE);
    return {
        {"HaltedNotTold", CheckId::ring, "queue states", without(state(3, spec::kHalted))},
        {"HaltedTooEarly", CheckId::ring, "queue states",
         followed_by(command(3, spec::kStopQueue), Observed::level, state_of_3, spec::kHalted)},
        {"ErrorInStopping", CheckId::ring, "queue states",
         followed_by(command(3, spec::kStopQueue), Observed::level, state_of_3, spec::kError)},
        {"ErrorInAReset", CheckId::ring, "QUE-06",
         followed_by(kResetSet, Observed::level, state_of_5, spec::kError)},
        {"LookInAReset", CheckId::ring, "QUE-06",
         followed_by(kResetSet, Observed::available_index, 5, 1)},
        {"LookInHalted", CheckId::ring, "SYS-05",
         followed_by(state(3, spec::kHalted), Observed::available_index, 3, 1)},
        {"ElementBehindAbort", CheckId::ring, "queue states",
         followed_by(command(1, spec::kAbortQueue), Observed::used_element, 1, 0, 1)},
        {"IndexBehindAbort", CheckId::ring, "queue states",
         followed_by(command(1, spec::kAbortQueue), Observed::used_index, 1, 1, 1)},
        {"FetchInAReset", CheckId::chain, "QUE-06",
         followed_by(kResetSet, Observed::fetch, 5, 1, 5)},
        {"DiscardedChainIsLost", CheckId::ring, "VHU-04", nullptr, "discarded chains are lost"},
        {"DiscardBehindStop", CheckId::chain, "SYS-06",
         followed_by(command(3, spec::kStopQueue), Observed::discard, 3, 0, 0)},
        {"DiscardOfAnotherChain", CheckId::chain, "SYS-06",
         with_chain(at(Observed::discard, 1), 0)},
        {"DiscardTooEarly", CheckId::chain, "QUE-09",
         followed_by(command(1, spec::kAbortQueue), Observed::discard, 1, 0, 1)},
        {"StartBehindAbort", CheckId::chain, "QUE-09",
         followed_by(command(1, spec::kAbortQueue), Observed::dma_begin, 1, kElement, 1)},
        {"GenerationStays", CheckId::chain, "QUE-08", without(at(Observed::frame_end, 0))},
        {"LateEndWithEffect", CheckId::dma, "QUE-04",
         with_value(at(Observed::dma_end, 1, NO_EFFECT | kData), kData)},
        {"EndWithoutEffect", CheckId::dma, "QUE-04",
         with_value(at(Observed::dma_end, 3, kData), NO_EFFECT | kData)},
        {"LateBytes", CheckId::dma, "DEV-12",
         followed_by(kResetSet, Observed::guest_write, 0, 60, 0x1000)},
        {"NoNotificationOfTheLink", CheckId::notify, "HIF-04",
         without(at(Observed::config_notify))},
        {"TwoNotificationsOfTheLink", CheckId::notify, "HIF-04",
         twice(at(Observed::config_notify))},
        {"NoNotificationAtHalted", CheckId::notify, "COA-05", nullptr, "M-02"},
        {"DiscardIsNoOutcome", CheckId::count, "BEH-03", without(at(Observed::frame_end, 0))},
    };
}
INSTANTIATE_TEST_SUITE_P(Card, LifeSamples, testing::ValuesIn(card_samples()),
                         [](const auto& row) { return std::string{row.param.name}; });

std::vector<Sample> firmware_samples() {
    return {
        {"AbortTooEarly", CheckId::queue, "QRC-01", nullptr, "F-14"},
        {"SecondCall", CheckId::queue, "QRC-06", nullptr, "one call with FORCE"},
        {"AgeNotRead", CheckId::queue, "HLT-01", nullptr, "no look at the age"},
        {"RateBeforeResume", CheckId::rate, "QRC-04", nullptr, "RESUME bare"},
        {"DefaultsTooEarly", CheckId::bank, "HRS-01", nullptr, "F-16"},
        {"SweepsOnly", CheckId::time, "LOP-05", nullptr, "timer for sweeps only"},
    };
}
INSTANTIATE_TEST_SUITE_P(Firmware, LifeSamples, testing::ValuesIn(firmware_samples()),
                         [](const auto& row) { return std::string{row.param.name}; });

/// The check fails by this rule somewhere. An earlier check may have found the cause.
void expect_among(const std::vector<Violation>& found, CheckId check, std::string_view rule) {
    EXPECT_TRUE(std::ranges::any_of(found, [&](const Violation& violation) {
        return violation.check == check && violation.rule == rule;
    })) << lines_of(found);
}

// The bounds on time stand behind the checks of each step, which name the cause first.
TEST(LifeSample, HaltedTooLate) {
    for (const std::string_view defect : {"", "F-13"}) {
        RingPlay play{life(defect)};
        play.latency().set(1, DmaStep::data, kStuck);
        play.transmit(1, numbered_frame(60, 1));
        play.run_for(10'000);
        play.card().set_host_enable(1, false);
        play.run_for(kMillisecond);
        play.card().set_host_enable(1, true);
        play.run_for(70 * kMillisecond);
        const auto found = play.finish();
        if (defect.empty()) {
            EXPECT_EQ(lines_of(found), "");
        } else {
            expect_among(found, CheckId::time, "QRC-03");
        }
    }
}

/// The link falls and comes back while a reset is on its way.
std::vector<Violation> link_in_a_reset(const RingPlay::Setup& setup) {
    RingPlay play{setup};
    play.run_for(kMillisecond);
    int changes = 0;
    play.interrupt([&changes](const nic::Access& access, nic::Stimulus& card) {
        const bool aborts = access.write && access.address == spec::queue_reg(0, REG_Q_CMD);
        if (aborts && changes == 0) {
            card.set_link(false, 0);
        } else if (access.write && access.address == spec::reg(REG_HOST_STATUS)) {
            card.set_link(true, 10'000'000);
            ++changes;
        }
    });
    play.restart_device();
    play.interrupt(nullptr);
    play.run_for(kMillisecond);
    EXPECT_EQ(changes, 2);
    return play.finish();
}

TEST(LifeSample, LinkInAReset) {
    EXPECT_EQ(lines_of(link_in_a_reset(life({}))), "");
    for (const std::string_view defect : {"no notice at DRIVER_OK", "two changes are none"}) {
        expect_found(link_in_a_reset(life(defect)), CheckId::notify, "HIF-04");
    }
    expect_found(link_in_a_reset(life({}, twice(at(Observed::config_notify)))), CheckId::notify,
                 "HIF-04");
}

TEST(LifeSample, ResetTooLate) {
    expect_among(violations_of(life("no end of the reset")), CheckId::time, "RST-05");
}

TEST(LifeSample, CommandTooLate) {
    for (const bool shown : {true, false}) {
        const Edit all = [](const Observation& entry, const Pass& pass, GuestMemory&) {
            pass(entry);
        };
        RingPlay play{life({}, shown ? all : without(at(Observed::dma_end, kControl, kStatus)))};
        play.command(directed::set_promiscuous(1));
        play.run_for(130 * kMillisecond);
        const auto found = play.finish();
        if (shown) {
            EXPECT_EQ(lines_of(found), "");
        } else {
            expect_among(found, CheckId::time, "CCX-05");
        }
    }
}

TEST(LifeSample, NoDiscard) {
    expect_among(violations_of(life({}, without(at(Observed::discard, 1)))), CheckId::chain,
                 "QUE-09");
}

TEST(LifeSample, RecoveryTooLate) {
    for (const std::string_view defect : {"", "late recovery"}) {
        RingPlay play{life(defect)};
        play.latency().set(1, DmaStep::data, kStuck);
        play.transmit(1, numbered_frame(60, 1));
        play.run_for(45 * kMillisecond);
        const auto found = play.finish();
        if (defect.empty()) {
            EXPECT_EQ(lines_of(found), "");
        } else {
            expect_among(found, CheckId::time, "HLT-01");
        }
    }
}

/// `peek` gives one more than the right value of this register at the shutdown.
TEST(LifeSample, ShutdownWithAnotherValue) {
    struct Register {
        std::uint32_t offset;
        std::string_view rule;
    };
    const std::uint32_t in_flight = REG_QUEUE_BASE + REG_QUEUE_STRIDE + REG_Q_INFLIGHT;
    constexpr std::uint32_t kFirstCounter = 0x500;
    constexpr std::uint32_t kFetchedCounter = kFirstCounter + (4 * 11);
    for (const Register& each : {Register{.offset = in_flight, .rule = "SYS-06"},
                                 Register{.offset = REG_TBL_OLDEST, .rule = "SYS-06"},
                                 Register{.offset = kFirstCounter, .rule = "BEH-03"},
                                 Register{.offset = kFetchedCounter, .rule = "BEH-04"}}) {
        RingPlay::Setup setup = life({});
        setup.habits.answer = [&each](std::uint32_t offset, std::uint32_t value) {
            return offset == each.offset ? value + 1 : value;
        };
        expect_among(violations_of(setup), CheckId::drain, each.rule);
    }
}

TEST(LifeSample, ShutdownWithWork) {
    RingPlay play{life({})};
    play.latency().set(1, DmaStep::data, kStuck);
    play.transmit(1, numbered_frame(60, 1));
    play.card().expect_shutdown();
    expect_found(play.finish(), CheckId::drain, "SYS-06");
}

/// R-04: the record ends without the last used element and what follows from it.
TEST(LifeSample, LastElementLost) {
    // In a run that ends without a shutdown nobody asks for it.
    for (const bool lost : {false, true}) {
        bool open = false;
        const Edit forget = [lost, &open](const Observation& entry, const Pass& pass,
                                          GuestMemory&) {
            open |= lost && entry.kind == Observed::used_element && entry.address == 1;
            if (!open) {
                pass(entry);
            }
        };
        RingPlay play{life({}, forget)};
        play.transmit(1, numbered_frame(60, 1));
        play.run_for(20'000);
        play.card().expect_shutdown();
        const auto found = play.finish();
        if (lost) {
            expect_among(found, CheckId::drain, "SYS-06");
        } else {
            EXPECT_EQ(lines_of(found), "");
        }
    }
}

// Orders that are legal, although a check may take them for a mistake. Each stands next to the
// mistake that it resembles.

/// Queue 1 starts again at a link that has become slower than the rate of queue 3.
std::vector<Violation> slower_link(std::string_view defect) {
    RingPlay play{life(defect)};
    const auto restart = [&play](std::uint32_t queue) {
        play.card().set_host_enable(queue, false);
        play.run_for(kMillisecond);
        play.card().set_host_enable(queue, true);
        play.run_for(kMillisecond);
    };
    play.card().set_link(true, 4'294'967'295);
    restart(1);
    restart(3);
    play.card().set_link(true, 1'000'000);
    restart(1);
    const auto rate = [&play](std::uint32_t queue) {
        return play.card().peek(REG_QUEUE_BASE + (queue * REG_QUEUE_STRIDE) + REG_Q_RATE);
    };
    if (defect.empty()) {
        EXPECT_EQ(rate(1), 976U);
        EXPECT_EQ(rate(3), 4'194'303U);
    }
    return play.finish();
}
TEST(LifeSample, StartAtASlowerLink) {
    EXPECT_EQ(lines_of(slower_link({})), "");
    expect_found(slower_link("rate above the link"), CheckId::rate, "QOS-13");
    expect_found(slower_link("wrong floor"), CheckId::rate, "QRC-04");
}

/// Two frames of queue 1 are on their way back. The element of the first is stuck, and
/// everything of the second waits for it until FORCE.
std::vector<Violation> forced_while_waiting(std::string_view freedom, Edit tamper) {
    RingPlay::Setup setup = life({}, std::move(tamper));
    setup.habits.freedom = freedom;
    RingPlay play{setup};
    play.latency().set(1, DmaStep::element, kStuck);
    play.offer(1, numbered_frame(60, 1));
    play.transmit(1, numbered_frame(60, 2));
    play.run_for(10'000);
    play.latency().clear();
    play.card().set_host_enable(1, false);
    play.run_for(45 * kMillisecond);
    EXPECT_EQ(play.card().suite().timeline().device.queue_state(1), spec::kHalted);
    return play.finish();
}
TEST(LifeSample, OperationEndsAtForce) {
    const Target end = at(Observed::dma_end, 1, NO_EFFECT | kIndex);
    for (const std::string_view freedom : {"", "ends ahead of the discards"}) {
        EXPECT_EQ(lines_of(forced_while_waiting(freedom, nullptr)), "");
        expect_found(forced_while_waiting(freedom, with_value(end, kIndex)), CheckId::dma,
                     "QUE-04");
        expect_found(forced_while_waiting(
                         freedom, followed_by(command(1, spec::kForceQueue), Observed::guest_write,
                                              1, 2, directed::used_ring(1) + 2)),
                     CheckId::dma, "DEV-12");
    }
    // Only the entries of one time have no order.
    expect_among(forced_while_waiting("", without(end)), CheckId::dma, "DEV-10");
}

/// The host ends the index of a frame, and the next one lacks tokens at this moment.
std::vector<Violation> frame_held_at_an_end(std::string_view freedom, bool asks, bool lies) {
    constexpr std::uint32_t kThrottled = REG_QUEUE_BASE + REG_QUEUE_STRIDE + REG_Q_THROTTLED;
    RingPlay::Setup setup = life({});
    setup.profile = nic::Profile::small;
    setup.habits.freedom = freedom;
    setup.habits.answer = [lies](std::uint32_t offset, std::uint32_t value) {
        return lies && offset == kThrottled ? 0 : value;
    };
    RingPlay play{setup};
    play.latency().set(1, DmaStep::index, kStuck);
    for (std::uint8_t i = 0; i < 3; ++i) {
        play.offer(1, numbered_frame(1'518, i));
    }
    play.card().ring_doorbell(1);
    play.run_for(200'000);
    EXPECT_EQ(play.card().peek(kThrottled), 0U);
    const std::uint64_t oldest = play.card().suite().timeline().rings.queues()[1].chains[0].number;
    play.card().finish_dma(oldest, DmaStep::index);
    EXPECT_EQ(play.card().peek(kThrottled), freedom.empty() && !lies ? 1U : 0U);
    if (asks) {
        // Another call at this time does not make it later.
        play.card().ring_doorbell(3);
    }
    play.run_for(100'000);
    return play.finish();
}
TEST(LifeSample, LookBehindTheEndOfAnOperation) {
    for (const bool asks : {false, true}) {
        for (const std::string_view freedom : {"", "look behind finish_dma"}) {
            EXPECT_EQ(lines_of(frame_held_at_an_end(freedom, asks, false)), "");
        }
        expect_found(frame_held_at_an_end({}, asks, true), CheckId::count, "DEV-08");
    }
}

/// Three frames of queue 1, of which the last waits for tokens. Then the host makes `more` places
/// in its ring available.
struct BrokenBehindAFrame {
    std::vector<Violation> found;
    std::uint32_t state_at_doorbell = 0;
    std::uint32_t state = 0;
    std::uint32_t fetched = 0;
};
BrokenBehindAFrame broken_behind_a_frame(std::string_view defect, std::uint32_t more) {
    RingPlay play{life(defect)};
    for (std::uint8_t i = 0; i < 3; ++i) {
        play.offer(1, numbered_frame(1'518, i));
    }
    play.card().ring_doorbell(1);
    play.run_for(100'000);
    const auto peek = [&play](std::uint32_t offset) {
        return play.card().peek(REG_QUEUE_BASE + REG_QUEUE_STRIDE + offset);
    };
    EXPECT_EQ(peek(REG_Q_THROTTLED), 1U);
    directed::GuestMemory& memory = play.memory();
    memory.set_available(1, static_cast<std::uint16_t>(memory.available(1) + more));
    play.card().ring_doorbell(1);
    BrokenBehindAFrame result;
    result.state_at_doorbell = peek(REG_Q_STATE);
    play.run_for(3 * kMillisecond);
    result.state = peek(REG_Q_STATE);
    result.fetched = play.card().peek(
        REG_COUNTER_BASE + (4 * std::to_underlying(nic::reference::Counter::tx_fetched)));
    result.found = play.finish();
    return result;
}
TEST(LifeSample, BrokenRingBehindAWaitingFrame) {
    // DEV-11: the queue looks at its ring only when the frame has its tokens.
    const BrokenBehindAFrame right = broken_behind_a_frame({}, 300);
    EXPECT_EQ(lines_of(right.found), "");
    EXPECT_EQ(right.state_at_doorbell, spec::kRun);
    EXPECT_EQ(right.state, spec::kError);
    EXPECT_EQ(right.fetched, 3U);
    const BrokenBehindAFrame wrong = broken_behind_a_frame("a look while a frame waits", 300);
    expect_found(wrong.found, CheckId::ring, "RNG-10");
    EXPECT_EQ(wrong.state_at_doorbell, spec::kError);
}

/// One frame with a doorbell and two behind it without. The queue sees them at the end of the
/// first one, and the limiter holds the third. `answer` stands for each Q_THROTTLED.
std::vector<Violation> frames_without_a_doorbell(std::uint32_t frames,
                                                 std::optional<std::uint32_t> answer) {
    constexpr std::uint32_t kThrottled = REG_QUEUE_BASE + REG_QUEUE_STRIDE + REG_Q_THROTTLED;
    RingPlay::Setup setup = life({});
    setup.profile = nic::Profile::small;
    setup.habits.answer = [answer](std::uint32_t offset, std::uint32_t value) {
        return offset == kThrottled ? answer.value_or(value) : value;
    };
    RingPlay play{setup};
    play.transmit(1, numbered_frame(1'518, 0));
    for (std::uint32_t i = 1; i < frames; ++i) {
        play.offer(1, numbered_frame(1'518, static_cast<std::uint8_t>(i)));
    }
    play.run_for(20'000);
    if (!answer) {
        EXPECT_EQ(play.card().peek(kThrottled), frames == 3 ? 1U : 0U);
    }
    // The third frame has its tokens, and is still in flight.
    play.latency().set(1, DmaStep::data, 5 * kMillisecond);
    play.run_for(14 * kMillisecond);
    EXPECT_EQ(play.card().peek(REG_QUEUE_BASE + REG_QUEUE_STRIDE + REG_Q_INFLIGHT), frames - 2);
    play.card().ring_doorbell(3);
    play.run_for(5 * kMillisecond);
    return play.finish();
}
TEST(LifeSample, FrameWithoutADoorbellIsHeld) {
    for (const std::uint32_t frames : {2U, 3U}) {
        EXPECT_EQ(lines_of(frames_without_a_doorbell(frames, {})), "");
        expect_found(frames_without_a_doorbell(frames, frames == 3 ? 0 : 1), CheckId::count,
                     "DEV-08");
    }
}

/// Queue 1 is ABORTING. Its operation ends while a sweep reads the states, `early_us` and a few
/// microseconds before the deadline. A pass for FATAL follows, and the deadline comes. For the
/// right number of `passes` before the sweep the next one is a rotating pass, which serves TIMER
/// although QUEUE is pending.
struct NearDeadline {
    std::vector<Violation> found;
    /// A later TIMER pass has issued RESUME.
    bool resumed_by_timer = false;
};
NearDeadline near_deadline(std::string_view defect, std::uint32_t early_us, std::uint32_t phase_us,
                           std::uint32_t passes) {
    RingPlay play{life(defect)};
    nic::checks::JudgedMachine& card = play.card();
    const auto& timeline = card.suite().timeline();
    play.latency().set(1, DmaStep::data, kStuck);
    play.transmit(1, numbered_frame(60, 1));
    NearDeadline result;
    bool ended = false;
    play.interrupt([&](const nic::Access& access, nic::Stimulus& stimulus) {
        const bool timer = timeline.cpu.served() == EVENT_TIMER;
        if (!ended && timer && access.address == spec::queue_reg(1, REG_Q_STATE) &&
            timeline.device.queue_state(1) == spec::kAborting) {
            const std::uint32_t now_us = stimulus.peek(REG_TIME_US);
            const auto deadline = timeline.reconciler.earliest_deadline();
            if (deadline && *deadline - early_us - now_us - 1 < 50) {
                ended = true;
                stimulus.finish_dma(timeline.rings.queues()[1].chains.front().number,
                                    DmaStep::data);
                stimulus.raise_event(EVENT_FATAL);
            }
        } else if (ended && timer && access.write && access.value == spec::kResumeQueue &&
                   access.address == spec::queue_reg(1, REG_Q_CMD)) {
            result.resumed_by_timer = true;
        }
    });
    // The two deadlines together take as long as four sweeps, and a few passes more.
    const std::uint32_t begin_us = timeline.cpu.next_sweep().value_or(0) + 10'000 - phase_us;
    const auto run_until = [&](std::uint32_t time_us) {
        play.run_for((time_us - card.peek(REG_TIME_US)) * std::uint64_t{1'000});
    };
    run_until(begin_us);
    card.set_host_enable(1, false);
    play.run_for(kMillisecond);
    card.set_host_enable(1, true);
    run_until(begin_us + 39'000 - early_us);
    for (std::uint32_t i = 0; i < passes; ++i) {
        card.raise_event(EVENT_TABLE);
        play.run_for(50'000);
    }
    run_until(begin_us + 50'000);
    result.found = play.finish();
    return result;
}
TEST(LifeSample, HaltedInASweepBeforeTheDeadline) {
    std::uint32_t legal = 0;
    std::uint32_t early = 0;
    for (std::uint32_t phase_us = 0; phase_us < 3; ++phase_us) {
        for (std::uint32_t passes = 4; passes < 8; ++passes) {
            const NearDeadline right = near_deadline({}, 0, phase_us, passes);
            EXPECT_EQ(lines_of(right.found), "");
            legal += right.resumed_by_timer ? 1 : 0;
            // The same, but 10 ms before the deadline.
            const NearDeadline wrong =
                near_deadline("early end of ABORTING", 10'000, phase_us, passes);
            if (wrong.resumed_by_timer) {
                expect_found(wrong.found, CheckId::queue, "QRC-01");
                ++early;
            }
        }
    }
    EXPECT_GT(legal, 0U);
    EXPECT_GT(early, 0U);
}

/// The status byte of a command is stuck. The next available index of a ring is too large when
/// the queue recovers.
std::vector<Violation> broken_ring_at_recovery(std::uint32_t broken) {
    RingPlay play{life({})};
    play.latency().set(kControl, DmaStep::status, kStuck);
    play.memory().offer_command(kControl, 0, directed::set_promiscuous(1));
    play.card().ring_doorbell(kControl);
    play.run_for(kMillisecond);
    directed::GuestMemory& memory = play.memory();
    memory.set_available(broken, static_cast<std::uint16_t>(memory.available(broken) + 300));
    play.card().ring_doorbell(broken);
    play.run_for(400 * kMillisecond);
    return play.finish();
}
TEST(LifeSample, CommandBehindABrokenRing) {
    // The queue stays in ERROR until the host acts.
    EXPECT_EQ(lines_of(broken_ring_at_recovery(kControl)), "");
    // Each recovery reads the command again, and its status byte sticks again.
    EXPECT_EQ(lines_of(broken_ring_at_recovery(1)), "");
}

/// A command waits for an old generation for 130 ms. Then the host switches the control queue
/// off and on.
std::vector<Violation> command_behind_a_hold(bool toggles, bool shown) {
    const Edit all = [](const Observation& entry, const Pass& pass, GuestMemory&) { pass(entry); };
    RingPlay play{life({}, shown ? all : without_each(at(Observed::dma_end, kControl, kStatus)))};
    nic::checks::JudgedMachine& card = play.card();
    card.hold_old_generation(true);
    play.memory().offer_command(kControl, 0, directed::set_promiscuous(1));
    card.ring_doorbell(kControl);
    play.run_for(130 * kMillisecond);
    if (toggles) {
        card.set_host_enable(kControl, false);
        play.run_for(kMillisecond);
    }
    card.hold_old_generation(false);
    card.set_host_enable(kControl, true);
    play.run_for(130 * kMillisecond);
    return play.finish();
}
TEST(LifeSample, CommandBehindAHold) {
    for (const bool toggles : {false, true}) {
        EXPECT_EQ(lines_of(command_behind_a_hold(toggles, true)), "");
        expect_among(command_behind_a_hold(toggles, false), CheckId::time, "CCX-05");
    }
}

/// A command waits for an old generation, whose TABLE event was lost, so the last TABLE pass has
/// read two equal values. ABORT empties its slot, and a CTRL pass finds it empty. The command waits
/// on until a TABLE pass or another command drops it (CCX-03). What the sweep raises shows in
/// the event of the next pass.
enum class Then : std::uint8_t { nothing, generation_ends, wrong_command };
struct EmptySlot {
    std::vector<Violation> found;
    /// TABLE passes behind the change, which only the sweep can cause.
    std::size_t table_passes = 0;
};
EmptySlot sweep_behind_an_empty_slot(std::string_view defect, Then then) {
    RingPlay play{life(defect)};
    nic::checks::JudgedMachine& card = play.card();
    card.lose_next(EVENT_TABLE);
    card.hold_old_generation(true);
    play.memory().offer_command(kControl, 0, directed::set_promiscuous(1));
    card.ring_doorbell(kControl);
    play.run_for(kMillisecond);
    card.set_host_enable(kControl, false);
    play.run_for(25 * kMillisecond);
    EXPECT_EQ(card.peek(REG_CC_STATE), 0U);
    EXPECT_NE(card.peek(REG_TBL_OLDEST), card.peek(REG_TBL_GEN));
    if (then == Then::generation_ends) {
        card.lose_next(EVENT_TABLE);
        card.hold_old_generation(false);
    } else if (then == Then::wrong_command) {
        card.post_command(std::vector<std::uint8_t>{0, 0, 7});
    }
    EmptySlot result;
    play.interrupt([&](const nic::Access& access, nic::Stimulus&) {
        const bool clears = access.write && access.address == spec::reg(REG_EV_PENDING);
        result.table_passes += clears && access.value == 1U << EVENT_TABLE ? 1 : 0;
    });
    play.run_for(25 * kMillisecond);
    play.interrupt(nullptr);
    card.hold_old_generation(false);
    play.run_for(25 * kMillisecond);
    result.found = play.finish();
    return result;
}
TEST(LifeSample, SweepBehindAnEmptySlot) {
    constexpr std::string_view kDrops = "an empty slot drops the command";
    // The values differ, as the waiting command expects.
    const EmptySlot differs = sweep_behind_an_empty_slot({}, Then::nothing);
    EXPECT_EQ(lines_of(differs.found), "");
    EXPECT_EQ(differs.table_passes, 0U);
    expect_found(sweep_behind_an_empty_slot(kDrops, Then::nothing).found, CheckId::loop, "LOP-02");
    // They are equal, so the event was lost. The pass drops the command.
    const EmptySlot equal = sweep_behind_an_empty_slot({}, Then::generation_ends);
    EXPECT_EQ(lines_of(equal.found), "");
    EXPECT_EQ(equal.table_passes, 1U);
    expect_found(sweep_behind_an_empty_slot(kDrops, Then::generation_ends).found, CheckId::loop,
                 "LOP-02");
}
TEST(LifeSample, SweepBehindAWrongCommand) {
    // Nothing waits, and the last TABLE pass has read two equal values.
    const EmptySlot right = sweep_behind_an_empty_slot({}, Then::wrong_command);
    EXPECT_EQ(lines_of(right.found), "");
    EXPECT_EQ(right.table_passes, 1U);
    expect_found(
        sweep_behind_an_empty_slot("a wrong command drops nothing", Then::wrong_command).found,
        CheckId::loop, "LOP-01");
}

using Counts = std::map<std::string, std::uint64_t>;

/// The bins that this play has reached, behind those of the start.
Counts counted(const std::function<void(RingPlay&)>& act) {
    RingPlay play{life({})};
    const auto all = [&] { return play.card().suite().queue_coverage().bins(); };
    Counts counts;
    const Counts start = all();
    act(play);
    EXPECT_EQ(lines_of(play.finish()), "");
    for (const auto& [name, count] : all()) {
        if (count != start.at(name)) {
            counts[name] = count - start.at(name);
        }
    }
    return counts;
}

TEST(QueueCoverage, NamesEveryBin) {
    const nic::checks::QueueCoverage none{4};
    const auto names = [&none](std::string_view prefix) {
        return std::ranges::count_if(
            none.bins(), [&](const auto& bin) { return bin.first.starts_with(prefix); });
    };
    EXPECT_EQ(names("X-02"), 40);  // 10 commands, 4 states of the card
    EXPECT_EQ(names("X-04"), 76);  // 3 * 6 * 3, and 8, 8 and 6 with operations
    EXPECT_EQ(names("X-05"), 40);  // 36, and 4 guards
    EXPECT_EQ(names("X-06"), 17);  // 2, 3, 4, 2, 2 and 4
    EXPECT_EQ(names("X-07"), 28);  // 7 * 2 * 2
    EXPECT_EQ(names("X-08"), 35);  // 7 * 5
    EXPECT_EQ(names("X-14"), 30);  // 5 * 6
    EXPECT_EQ(none.empty_bins().size(), 266U);
}

TEST(QueueCoverage, CountsTheStart) {
    RingPlay play{life({})};
    const Counts counts = play.card().suite().queue_coverage().bins();
    EXPECT_EQ(counts.at("X-04 DISABLED, enable, RX"), 4U);
    EXPECT_EQ(counts.at("X-04 DISABLED, enable, TX"), 4U);
    EXPECT_EQ(counts.at("X-04 DISABLED, enable, control"), 1U);
    EXPECT_EQ(counts.at("X-05 DISABLED, START"), 9U);
    EXPECT_EQ(play.card().suite().queue_coverage().empty_bins().size(), 266U - 4U);
}

TEST(QueueCoverage, CountsAStop) {
    EXPECT_EQ(counted([](RingPlay& play) {
                  play.latency().set(1, DmaStep::data, 200'000);
                  play.transmit(1, numbered_frame(60, 1));
                  play.run_for(10'000);
                  play.card().set_host_enable(1, false);
                  play.run_for(kMillisecond);
                  play.card().set_host_enable(1, true);
              }),
              (Counts{{"X-04 RUN, stop, TX", 1},
                      {"X-05 RUN, STOP", 1},
                      {"X-04 STOPPING, DMA completion, TX", 3},
                      {"X-04 HALTED, enable, TX", 1},
                      {"X-05 HALTED, RESUME", 1}}));
}

TEST(QueueCoverage, CountsAChangeBeforeTheCommand) {
    EXPECT_EQ(
        counted([](RingPlay& play) {
            play.interrupt([done = false](const nic::Access& access, nic::Stimulus& card) mutable {
                if (!done && access.address == spec::queue_reg(1, REG_Q_CMD)) {
                    done = true;
                    card.set_host_enable(1, true);
                }
            });
            play.card().set_host_enable(1, false);
        }),
        (Counts{{"X-04 RUN, stop, TX", 1},
                {"X-04 RUN, enable, TX", 1},
                {"X-05 RUN, STOP", 1},
                {"X-06 enable before STOP", 1},
                {"X-05 HALTED, RESUME", 1}}));
}

TEST(QueueCoverage, CountsBadRingsAndStuckOperations) {
    EXPECT_EQ(counted([](RingPlay& play) {
                  play.card().allow_slow_dma();
                  play.latency().set(1, DmaStep::data, 30 * kMillisecond);
                  play.offer(1, numbered_frame(60, 1));
                  for (const std::uint32_t queue : {1U, 3U}) {
                      const std::uint16_t next = play.memory().available(queue);
                      play.memory().put(queue, next, 300);
                      play.memory().set_available(queue, static_cast<std::uint16_t>(next + 1));
                      play.card().ring_doorbell(queue);
                  }
                  play.run_for(21 * kMillisecond);
                  play.card().request_reset();
              }),
              (Counts{{"X-08 index, TX, others in flight", 1},
                      {"X-08 index, TX, none in flight", 1},
                      {"X-04 RUN, reset, RX", 4},
                      {"X-04 RUN, reset, TX", 2},
                      {"X-04 ERROR, reset, TX", 2},
                      {"X-04 RUN, reset, control", 1},
                      {"X-05 RUN, ABORT", 7},
                      {"X-05 ERROR, ABORT", 2},
                      // Queue 1 still waits for its operation, which is older than 20 ms.
                      {"X-04 ABORTING, DMA stuck, TX", 1},
                      {"X-05 HALTED, RELEASE", 8}}));
}

TEST(QueueCoverage, CountsFramesAndCommands) {
    EXPECT_EQ(counted([](RingPlay& play) {
                  nic::checks::JudgedMachine& card = play.card();
                  card.receive(directed::packet(directed::Flow::f1), card.now_ns(), 200);
                  play.run_for(10'000);
                  play.command(directed::set_promiscuous(1));
                  card.hold_old_generation(true);
                  play.memory().offer_command(kControl, 0, directed::rss_config());
                  card.ring_doorbell(kControl);
                  play.run_for(10'000);
                  card.hold_old_generation(false);
                  play.run_for(10'000);
                  card.receive(directed::plain_frame(directed::kFactory), card.now_ns(), 200);
                  play.run_for(10'000);
                  card.set_host_enable(0, false);
                  play.run_for(10'000);
                  card.receive(directed::plain_frame(directed::kFactory), card.now_ns(), 200);
              }),
              (Counts{{"X-14 1 pairs, TCP", 1},
                      {"X-02 PROMISC, idle", 1},
                      {"X-02 RSS_CONFIG, old generation held", 1},
                      // The last frame has selected its virtqueue, too.
                      {"X-14 RSS, no IP", 2},
                      {"X-04 RUN, DMA completion, RX", 6},
                      {"X-04 RUN, DMA completion, control", 8},
                      {"X-04 RUN, stop, RX", 1},
                      {"X-05 RUN, STOP", 1},
                      {"X-07 QUEUE, RSS on, new generation", 1}}));
}

}  // namespace
}  // namespace rehearsal
