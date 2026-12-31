#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "edits.hpp"
#include "engine.hpp"
#include "host/checks/check.hpp"
#include "host/checks/queue_coverage.hpp"
#include "host/checks/spec.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"
#include "play.hpp"
#include "ring_play.hpp"
#include "tests/directed/rings.hpp"
#include "tests/directed/traffic.hpp"

// Notifications for several chains: each legal order passes, and each wrong card, firmware or
// record is found by its rule.
namespace rehearsal {
namespace {

using directed::coalesce_rx;
using directed::coalesce_tx;
using directed::numbered_frame;
using nic::DmaStep;
using nic::checks::Violation;

constexpr std::uint64_t kMicro = 1'000;
constexpr std::uint64_t kMilli = 1'000'000;
constexpr std::uint64_t kStuck = nic::DmaTiming::STUCK;
/// In ns 704 more than 32 bits hold.
constexpr std::uint32_t kOver32Bits = 4'294'968;

/// A play with queue 1. All operations take 1,000 ns, so two frames that are sent some time
/// apart are used the same time apart.
struct Plays {
    RingPlay* play;

    void set(std::uint32_t packets, std::uint32_t usecs) const {
        play->command(coalesce_tx(packets, usecs));
    }
    void send(int frames = 1) const {
        for (int i = 0; i < frames; ++i) {
            play->offer(1, numbered_frame(60, 1));
        }
        play->card().ring_doorbell(1);
    }
    void wait_us(std::uint64_t time_us) const { play->run_for(time_us * kMicro); }
    void enable(bool on) const { play->card().set_host_enable(1, on); }
    /// Queue 1 leaves RUN with a chain that waits for a notification and one on its way.
    void leave(std::uint32_t packets, std::uint32_t usecs, std::uint64_t data_ns) const {
        set(packets, usecs);
        send();
        wait_us(20);
        play->latency().set(1, DmaStep::data, data_ns);
        send();
        wait_us(20);
        play->latency().clear();
    }
};

struct Step {
    std::string_view name;
    std::function<void(const Plays&)> act;
    std::uint32_t reads;     ///< Of avail.flags of queue 1, in this step.
    std::uint32_t notified;  ///< For queue 1.
};

/// Each step begins with nothing that waits, and ends so.
std::vector<Step> steps() {
    return {
        {"three chains of three",
         [](const Plays& on) {
             on.set(3, 100);
             on.send(3);
             on.wait_us(90);
         },
         1, 1},
        {"one chain and the time",
         [](const Plays& on) {
             on.send();
             on.wait_us(200);
         },
         1, 1},
        {"a chain at the end of the time",
         [](const Plays& on) {
             on.send();
             on.wait_us(100);
             on.send();
             on.wait_us(300);
         },
         1, 1},
        {"the last chain at the end of the time",
         [](const Plays& on) {
             on.set(2, 100);
             on.send();
             on.wait_us(100);
             on.send();
             on.wait_us(300);
         },
         1, 1},
        {"a smaller number for two chains",
         [](const Plays& on) {
             on.set(4, 5'000);
             on.send(2);
             on.wait_us(50);
             on.set(2, 5'000);
         },
         1, 1},
        {"a shorter time that is over",
         [](const Plays& on) {
             on.send();
             on.wait_us(300);
             on.set(4, 100);
         },
         1, 1},
        {"a value of 0 for a chain that waits",
         [](const Plays& on) {
             on.send();
             on.set(0, 100);
             on.send(2);
             on.wait_us(50);
         },
         3, 3},
        {"no packets",
         [](const Plays& on) {
             on.set(0, 0);
             on.send(2);
             on.wait_us(50);
         },
         2, 2},
        {"a timer that a test makes due",
         [](const Plays& on) {
             on.set(4, kOver32Bits);
             on.send();
             on.wait_us(50'000);
             on.play->card().expire_coalescing(1);
             on.wait_us(50);
         },
         1, 1},
        {"a driver that wants no notification",
         [](const Plays& on) {
             on.set(2, 100);
             on.play->memory().set_flags(1, 1);
             on.send();
             on.wait_us(300);
             on.play->memory().set_flags(1, 0);
             on.wait_us(300);
             on.send();
             on.wait_us(300);
         },
         2, 1},
        {"count and time in STOPPING",
         [](const Plays& on) {
             on.leave(2, 100, 200 * kMicro);
             on.enable(false);
             on.wait_us(1'000);
             on.enable(true);
             on.wait_us(1'000);
         },
         1, 1},
        {"time in ABORTING",
         [](const Plays& on) {
             on.leave(4, 25'000, kStuck);
             on.enable(false);
             on.wait_us(45'000);
             on.enable(true);
             on.wait_us(1'000);
             // The discarded chain comes back behind RESUME and waits alone.
             on.wait_us(26'000);
         },
         2, 2},
        {"time in ABORTING behind a reset",
         [](const Plays& on) {
             // ABORT comes at once and FORCE 20 ms later.
             on.leave(4, 10'000, kStuck);
             on.play->restart_device();
             on.wait_us(1'000);
         },
         0, 0},
    };
}

RingPlay::Setup coalescing(std::string_view defect, Edit tamper = nullptr, std::uint64_t seed = 0) {
    return {.habits = {.defect = defect, .seed = seed, .part = 3}, .tamper = std::move(tamper)};
}

/// Every step in one play.
std::vector<Violation> violations_of(const RingPlay::Setup& setup) {
    RingPlay play{setup};
    play.card().allow_slow_dma();
    for (const Step& step : steps()) {
        step.act({&play});
    }
    play.command(coalesce_rx(5, 200));
    play.card().receive(directed::plain_frame(directed::kFactory), play.card().now_ns(), 200);
    play.run_for(kMilli);
    play.card().expect_shutdown();
    return play.finish();
}

/// The firmware has part 2 only. The card has part 3, or part 2 as well if it is 0.
RingPlay::Setup behind_the_card(std::uint32_t card_part, std::string_view defect,
                                Edit tamper = nullptr) {
    RingPlay::Setup setup = coalescing(defect, std::move(tamper));
    setup.habits.part = 2;
    setup.habits.card_part = card_part;
    return setup;
}

TEST(CoalescingSample, RightOnePasses) { EXPECT_EQ(lines_of(violations_of(coalescing({}))), ""); }

TEST(CoalescingSample, RightOnePassesWithTheFirmwareOfPartTwo) {
    EXPECT_EQ(lines_of(violations_of(behind_the_card(3, {}))), "");
    EXPECT_EQ(lines_of(violations_of(behind_the_card(0, {}))), "");
}

TEST(CoalescingSample, CardOfPartTwoMustNotCoalesce) {
    expect_found(violations_of(behind_the_card(0, "coalescing before its part")), CheckId::notify,
                 "RNG-03");
}

TEST(CoalescingSample, CardOfPartThreeMustCoalesce) {
    expect_found(violations_of(behind_the_card(3, "no coalescing")), CheckId::notify, "COA-02");
}

TEST(CoalescingSample, NotifiesAsOftenAsThePageSays) {
    std::uint32_t reads = 0;
    std::uint32_t notified = 0;
    RingPlay play{coalescing({}, [&](const Observation& entry, const Pass& pass, GuestMemory&) {
        reads += entry.kind == Observed::available_flags && entry.address == 1 ? 1 : 0;
        notified += entry.kind == Observed::notify && entry.address == 1 ? 1 : 0;
        pass(entry);
    })};
    play.card().allow_slow_dma();
    for (const Step& step : steps()) {
        reads = 0;
        notified = 0;
        step.act({&play});
        EXPECT_EQ(reads, step.reads) << step.name;
        EXPECT_EQ(notified, step.notified) << step.name;
    }
    EXPECT_EQ(lines_of(play.finish()), "");
}

/// The free orders of docs/verification/stage-3.md, *What stays free in part 3*.
class CoalescingFreedom : public testing::TestWithParam<std::string_view> {};
INSTANTIATE_TEST_SUITE_P(Each, CoalescingFreedom,
                         testing::Values("late read of the flags", "expiry behind the call",
                                         "timer ahead of the other timers"));
TEST_P(CoalescingFreedom, Passes) {
    RingPlay::Setup setup = coalescing({});
    setup.habits.freedom = GetParam();
    EXPECT_EQ(lines_of(violations_of(setup)), "");
}
TEST(CoalescingSample, AnySeedPasses) {
    for (std::uint64_t seed = 1; seed <= 16; ++seed) {
        EXPECT_EQ(lines_of(violations_of(coalescing({}, nullptr, seed))), "") << seed;
    }
}

class CoalescingSamples : public testing::TestWithParam<Sample> {};
TEST_P(CoalescingSamples, IsFound) {
    const Sample& sample = GetParam();
    expect_found(violations_of(coalescing(sample.defect, sample.tamper)), sample.check,
                 sample.rule);
}
/// The same while the firmware is one part behind.
class CoalescingSamplesBehindTheCard : public testing::TestWithParam<Sample> {};
TEST_P(CoalescingSamplesBehindTheCard, IsFound) {
    const Sample& sample = GetParam();
    expect_found(violations_of(behind_the_card(3, sample.defect, sample.tamper)), sample.check,
                 sample.rule);
}

/// The n-th entry of this kind for queue 1, from 1 on, is lost, or it comes twice.
Edit nth(Observed kind, int number, int times) {
    return [=, count = std::make_shared<int>(0)](const Observation& entry, const Pass& pass,
                                                 GuestMemory&) {
        const bool hit = entry.kind == kind && entry.address == 1 && ++*count == number;
        for (int i = 0; i < (hit ? times : 1); ++i) {
            pass(entry);
        }
    };
}
/// The device does not see that the n-th notification of queue 1 is due.
Edit without_report(int number) {
    return [number, count = std::make_shared<int>(0)](const Observation& entry, const Pass& pass,
                                                      GuestMemory&) {
        const bool flags = entry.kind == Observed::available_flags;
        *count += flags && entry.address == 1 ? 1 : 0;
        const bool hit = (flags || entry.kind == Observed::notify) && entry.address == 1;
        if (!hit || *count != number) {
            pass(entry);
        }
    };
}
/// The n-th read of the flags of queue 1 and what follows it at the same time come behind the
/// next access of the firmware.
Edit behind_the_access(int number) {
    struct Held {
        int count = 0;
        std::vector<Observation> entries;
    };
    return [number, held = std::make_shared<Held>()](const Observation& entry, const Pass& pass,
                                                     GuestMemory&) {
        const bool flags = entry.kind == Observed::available_flags && entry.address == 1;
        if ((flags && ++held->count == number) ||
            (!held->entries.empty() && entry.kind == Observed::notify)) {
            held->entries.push_back(entry);
            return;
        }
        const bool access = entry.kind == Observed::read || entry.kind == Observed::write;
        pass(entry);
        if (access) {
            for (Observation late : held->entries) {
                late.time_ns = entry.time_ns;
                pass(late);
            }
            held->entries.clear();
        }
    };
}

std::vector<Sample> samples() {
    constexpr Observed kFlags = Observed::available_flags;
    constexpr Observed kNotify = Observed::notify;
    return {
        // The reads of queue 1 come in the order of `steps`.
        {"NoReadForTheCount", CheckId::notify, "COA-02", without_report(1)},
        {"NoReadForTheTime", CheckId::notify, "COA-02", without_report(2)},
        {"NoReadForBothAtOnce", CheckId::notify, "COA-02", without_report(4)},
        {"NoReadForTheSetting", CheckId::notify, "COA-03", without_report(5)},
        {"NoReadForTheNewTime", CheckId::notify, "COA-03", without_report(6)},
        {"NoReadForAZero", CheckId::notify, "COA-03", without_report(7)},
        {"NoReadForEachChain", CheckId::notify, "COA-01", without_report(8)},
        {"NoReadAtHalted", CheckId::notify, "COA-05", without_report(15)},
        {"TwoReads", CheckId::notify, "RNG-03", nth(kFlags, 1, 2)},
        {"NoNotification", CheckId::notify, "RNG-03", nth(kNotify, 1, 0)},
        {"TwoNotifications", CheckId::ring, "VHU-07", nth(kNotify, 1, 2)},
        {"TimeBehindAnAccess", CheckId::notify, "COA-02", behind_the_access(2)},
        {"CountOutOfTime", CheckId::notify, "COA-02", nullptr, "one chain more"},
        {"TimerIsNotCancelled", CheckId::notify, "COA-02", nullptr, "M-01"},
        {"NothingAtHalted", CheckId::notify, "COA-05", nullptr, "M-02"},
        {"SettingWaits", CheckId::notify, "COA-03", nullptr, "M-13"},
        {"ZeroPacketsWaitForTheTime", CheckId::notify, "COA-03", nullptr, "M-29"},
        {"NothingAtHaltedBehindAbort", CheckId::notify, "COA-05", nullptr, "M-49"},
        {"TimeInStopping", CheckId::notify, "COA-05", nullptr, "M-53"},
        {"FlagsKeepTheNumber", CheckId::notify, "RNG-03", nullptr, "M-54"},
        {"TimerFirst", CheckId::notify, "BEH-01", nullptr, "timer before the used index"},
        {"TimeOfTheLastChain", CheckId::notify, "COA-02", nullptr, "time from the last chain"},
        {"TimeOf32Bits", CheckId::notify, "COA-02", nullptr, "a time of 32 bits"},
        {"ControlQueue", CheckId::notify, "COA-01", nullptr, "coalescing of the control queue"},
        {"NotificationInAReset", CheckId::notify, "RNG-03", nullptr, "late notification"},
    };
}
INSTANTIATE_TEST_SUITE_P(Each, CoalescingSamples, testing::ValuesIn(samples()),
                         [](const auto& each) { return std::string{each.param.name}; });
INSTANTIATE_TEST_SUITE_P(Each, CoalescingSamplesBehindTheCard, testing::ValuesIn(samples()),
                         [](const auto& each) { return std::string{each.param.name}; });

TEST(CoalescingCoverage, NamesAndReachesEveryBin) {
    const nic::checks::QueueCoverage none{4, 3};
    EXPECT_EQ(none.empty_bins().size(), 274U);
    RingPlay play{coalescing({})};
    play.card().allow_slow_dma();
    std::map<std::string, std::uint64_t> counts;
    for (const Step& step : steps()) {
        step.act({&play});
    }
    for (const auto& [name, count] : play.card().suite().queue_coverage().bins()) {
        if (name.starts_with("X-09")) {
            counts[name] = count;
        }
    }
    // By hand from `steps`.
    EXPECT_EQ(counts, (std::map<std::string, std::uint64_t>{
                          {"X-09 count, RUN", 1},
                          {"X-09 count, STOPPING", 1},
                          {"X-09 both at once, RUN", 1},
                          {"X-09 both at once, STOPPING", 0},
                          {"X-09 timer, RUN", 6},
                          {"X-09 timer, STOPPING", 1},
                          {"X-09 timer, ABORTING", 1},
                          {"X-09 timer, ABORTING in a reset", 1},
                      }));
}

}  // namespace
}  // namespace rehearsal
