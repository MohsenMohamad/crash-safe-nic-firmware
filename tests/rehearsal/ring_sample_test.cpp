#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <memory>
#include <ostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "engine.hpp"
#include "host/checks/check.hpp"
#include "host/checks/spec.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"
#include "play.hpp"
#include "ring_play.hpp"
#include "tests/directed/rings.hpp"
#include "tests/directed/traffic.hpp"

// Each rule of the checks for rings, chains and queues fails when the card, the firmware or
// the record breaks it. The same play without a change passes.
namespace rehearsal {
namespace {

using directed::Bytes;
using directed::Flow;
using directed::GuestMemory;
using directed::numbered_frame;
using directed::packet;
using nic::DmaStep;
using nic::Observation;
using nic::Observed;
using nic::checks::CheckId;
using Edit = Tamper::Edit;
using Pass = Tamper::Pass;
namespace spec = nic::checks::spec;

constexpr std::uint32_t kStatus = static_cast<std::uint32_t>(DmaStep::status);
constexpr std::uint32_t kElement = static_cast<std::uint32_t>(DmaStep::element);
constexpr std::uint32_t kIndex = static_cast<std::uint32_t>(DmaStep::index);

/// Which entry a tamper aims at: the first one of this kind and address, and with this value
/// if there is one.
struct Target {
    Observed kind;
    std::uint32_t address = 0;
    std::int64_t value = -1;

    [[nodiscard]] bool matches(const Observation& entry) const {
        return entry.kind == kind && entry.address == address &&
               (value < 0 || std::cmp_equal(entry.value, value));
    }
};
Target at(Observed kind, std::uint32_t address = 0, std::int64_t value = -1) {
    return {.kind = kind, .address = address, .value = value};
}

using Action = std::function<void(Observation, const Pass&, GuestMemory&)>;
/// Does this with the first entry that matches, and passes on all others.
Edit at_first(Target target, Action action) {
    return [target, action = std::move(action), done = std::make_shared<bool>(false)](
               const Observation& entry, const Pass& pass, GuestMemory& memory) {
        if (!*done && target.matches(entry)) {
            *done = true;
            action(entry, pass, memory);
        } else {
            pass(entry);
        }
    };
}
Edit without(Target target) {
    return at_first(target, [](const Observation&, const Pass&, GuestMemory&) {});
}
Edit without_each(Target target) {
    return [target](const Observation& entry, const Pass& pass, GuestMemory&) {
        if (!target.matches(entry)) {
            pass(entry);
        }
    };
}
Edit with_value(Target target, std::uint32_t value) {
    return at_first(target, [value](Observation entry, const Pass& pass, GuestMemory&) {
        entry.value = value;
        pass(entry);
    });
}
Edit with_chain(Target target, std::uint64_t chain) {
    return at_first(target, [chain](Observation entry, const Pass& pass, GuestMemory&) {
        entry.guest = chain;
        pass(entry);
    });
}
Edit twice(Target target) {
    return at_first(target, [](const Observation& entry, const Pass& pass, GuestMemory&) {
        pass(entry);
        pass(entry);
    });
}
/// Another entry right behind this one, at the same time.
Edit followed_by(Target target, Observed kind, std::uint32_t address, std::uint32_t value,
                 std::uint64_t guest = 0) {
    return at_first(target, [=](const Observation& entry, const Pass& pass, GuestMemory&) {
        pass(entry);
        pass({.time_ns = entry.time_ns,
              .address = address,
              .value = value,
              .kind = kind,
              .guest = guest});
    });
}
/// A byte of guest memory is something else when the entry comes.
Edit with_byte(Target target, std::uint64_t address, std::uint8_t byte) {
    return at_first(target, [=](const Observation& entry, const Pass& pass, GuestMemory& memory) {
        memory.write(address, {byte});
        pass(entry);
    });
}

constexpr std::string_view kNoDefect;

struct Sample {
    std::string_view name;
    CheckId check;
    std::string_view rule;
    Edit tamper = nullptr;
    std::string_view defect = kNoDefect;
    friend void PrintTo(const Sample& each, std::ostream* out) { *out << each.name; }
};

constexpr std::uint32_t kControl = 8;
constexpr std::uint32_t kBadQueue = 7;

/// The play: a frame each way on two pairs, a command, an end by each reason, and last a
/// queue with a bad ring.
void play_samples(RingPlay& play) {
    nic::checks::JudgedMachine& card = play.card();
    card.receive(directed::plain_frame(directed::kFactory), card.now_ns() + 50, 200);
    play.run_for(10'000);
    play.transmit(1, numbered_frame(60, 1));
    play.run_for(10'000);
    play.offer(3, numbered_frame(1'518, 2));
    play.offer(3, numbered_frame(1'518, 3));
    play.offer(3, numbered_frame(1'518, 4));
    play.transmit(5, numbered_frame(1'518, 5));
    card.ring_doorbell(3);
    play.settle();
    // Its used element is visible ahead of the index.
    play.latency().set(kControl, DmaStep::index, 2'000);
    play.command(directed::rss_config());
    // Too short, too long and one that no buffer holds.
    const std::uint64_t place = directed::buffer(1, 9);
    play.memory().offer(1, 9, {{.address = place, .length = 25, .flags = 0, .next = 0}});
    card.ring_doorbell(1);
    play.settle();
    play.transmit(1, numbered_frame(60, 6));
    card.set_link(false, 0);
    play.settle();
    card.set_link(true, 25'000'000);
    play.run_for(1'000'000);
    play.memory().put(kBadQueue, 0, 256);
    play.memory().set_available(kBadQueue, 1);
    card.ring_doorbell(kBadQueue);
    play.run_for(100'000);
}

/// The check fails by this rule, and no other one fails at an earlier entry.
void expect_found(const std::vector<nic::checks::Violation>& found, CheckId check,
                  std::string_view rule) {
    ASSERT_FALSE(found.empty());
    EXPECT_TRUE(std::ranges::any_of(found, [&](const nic::checks::Violation& violation) {
        return violation.check == check && violation.rule == rule &&
               violation.entry == found.front().entry;
    })) << lines_of(found);
}

class RingSamples : public testing::TestWithParam<Sample> {};

TEST_P(RingSamples, IsFound) {
    const Sample& sample = GetParam();
    RingPlay play{{.habits = {.defect = sample.defect, .seed = 0, .part = 1},
                   .options = {},
                   .tamper = sample.tamper}};
    play_samples(play);
    expect_found(play.finish(), sample.check, sample.rule);
}

// Chain 0 is an RX chain of queue 0, 1 the first one of queue 1, 2 to 4 those of queues 3
// and 5, and 5 the command.
constexpr std::uint64_t kSlot = 4;
std::vector<Sample> ring_samples() {
    return {
        {"IndexNotRead", CheckId::ring, "VHU-07", without_each(at(Observed::available_index, 1))},
        {"IndexWrong", CheckId::ring, "VHU-07", with_value(at(Observed::available_index, 1), 2)},
        {"NotifyWithoutFlags", CheckId::ring, "VHU-07", without(at(Observed::available_flags, 1))},
        {"ReadInDisabled", CheckId::ring, "SYS-05",
         followed_by(at(Observed::cpu_start), Observed::available_index, 1, 0)},
        {"OtherHead", CheckId::ring, "RNG-01", with_value(at(Observed::fetch, 1), 1)},
        {"FetchFromEmptyRing", CheckId::ring, "RNG-01",
         followed_by(at(Observed::fetch, 1), Observed::fetch, 1, 1, 2)},
        {"OtherSlot", CheckId::ring, "RNG-01", with_value(at(Observed::used_element, 1), 1)},
        {"OtherUsedIndex", CheckId::ring, "RNG-01", with_value(at(Observed::used_index, 1), 2)},
        {"UsedIndexNotInRing", CheckId::ring, "RNG-01",
         with_byte(at(Observed::used_index, 1), directed::used_ring(1) + 2, 0)},
        {"IndexAheadOfElement", CheckId::ring, "RNG-02", without(at(Observed::used_element, 1))},
        {"UsedLength", CheckId::ring, "RNG-04",
         with_byte(at(Observed::used_element, 0), directed::used_ring(0) + kSlot + 4, 71)},
        {"UsedHead", CheckId::ring, "DEV-07",
         with_byte(at(Observed::used_element, 0), directed::used_ring(0) + kSlot, 1)},
        {"ElementOfAnotherChain", CheckId::ring, "DEV-07",
         with_chain(at(Observed::used_element, 3), 9)},
        {"IndexOfAnotherChain", CheckId::ring, "DEV-07",
         with_chain(at(Observed::used_index, 3), 9)},
        {"NoError", CheckId::ring, "RNG-11",
         [](const Observation& entry, const Pass& pass, GuestMemory&) {
             const bool told = entry.kind == Observed::level &&
                               (entry.address == spec::queue_reg(kBadQueue, REG_Q_ERR) ||
                                (entry.address == spec::queue_reg(kBadQueue, REG_Q_STATE)));
             if (!told) {
                 pass(entry);
             }
         }},
        {"OtherCause", CheckId::ring, "RNG-11",
         with_value(at(Observed::level, spec::queue_reg(kBadQueue, REG_Q_ERR)), 4)},
        {"NoCause", CheckId::ring, "queue states",
         without(at(Observed::level, spec::queue_reg(kBadQueue, REG_Q_ERR)))},
        {"OtherState", CheckId::ring, "queue states",
         with_value(at(Observed::level, spec::queue_reg(kBadQueue, REG_Q_STATE)), 4)},
        {"NextIndex", CheckId::ring, "VHU-04", nullptr, "wrong next index"},
    };
}
INSTANTIATE_TEST_SUITE_P(Ring, RingSamples, testing::ValuesIn(ring_samples()),
                         [](const auto& row) { return std::string{row.param.name}; });

std::vector<Sample> chain_samples() {
    return {
        {"NoFetch", CheckId::chain, "DEV-11", nullptr, "deaf to doorbells"},
        {"NumberOfChain", CheckId::chain, "record", with_chain(at(Observed::fetch, 1), 7)},
        {"QueueOfFetch", CheckId::chain, "record",
         followed_by(at(Observed::fetch, 1), Observed::fetch, 9, 0, 2)},
        {"FetchInDisabled", CheckId::chain, "queue states",
         followed_by(at(Observed::cpu_start), Observed::fetch, 1, 0, 0)},
        {"FetchWithoutFrame", CheckId::chain, "DEV-07", nullptr, "M-45"},
        {"DataNotBegun", CheckId::chain, "DEV-10", without(at(Observed::dma_begin, 1, 0))},
        {"StatusNotBegun", CheckId::chain, "DEV-10",
         without(at(Observed::dma_begin, kControl, kStatus))},
        {"IndexNotBegun", CheckId::chain, "DEV-10", without(at(Observed::dma_begin, 1, kIndex))},
        {"BegunTwice", CheckId::chain, "DEV-10", twice(at(Observed::dma_begin, 1, 0))},
        {"StatusTooEarly", CheckId::chain, "DEV-10",
         followed_by(at(Observed::fetch, kControl), Observed::dma_begin, kControl, kStatus, 6)},
        {"ElementTooEarly", CheckId::chain, "DEV-10",
         followed_by(at(Observed::fetch, 1), Observed::dma_begin, 1, kElement, 1)},
        {"BeginWithoutChain", CheckId::chain, "chains and DMA",
         followed_by(at(Observed::fetch, 1), Observed::dma_begin, 1, 0, 9)},
        {"Discard", CheckId::chain, "SYS-06",
         followed_by(at(Observed::fetch, 1), Observed::discard, 1, 0, 1)},
    };
}
INSTANTIATE_TEST_SUITE_P(Chain, RingSamples, testing::ValuesIn(chain_samples()),
                         [](const auto& row) { return std::string{row.param.name}; });

std::vector<Sample> dma_samples() {
    return {
        {"NoEnd", CheckId::dma, "DEV-10", without(at(Observed::dma_end, 1, 0))},
        {"NoEndOfIndex", CheckId::dma, "DEV-10", without(at(Observed::dma_end, 1, kIndex))},
        {"EarlyEnd", CheckId::dma, "DEV-10", nullptr, "early end"},
        {"EndTwice", CheckId::dma, "DEV-10", twice(at(Observed::dma_end, 1, 0))},
        {"EndWithoutEffect", CheckId::dma, "QUE-04",
         with_value(at(Observed::dma_end, 1, 0), nic::NO_EFFECT)},
        {"ElementNotShown", CheckId::dma, "DEV-10", without(at(Observed::used_element, kControl))},
        {"ForeignWrite", CheckId::dma, "DEV-12",
         followed_by(at(Observed::fetch, 1), Observed::guest_write, 1, 4, 0x1000)},
        {"PieceNotTold", CheckId::dma, "DEV-12", without(at(Observed::guest_write, 0, 72))},
        {"HeaderOfFrame", CheckId::dma, "RNG-05", nullptr, "M-19"},
        {"ByteOfFrame", CheckId::dma, "RNG-05",
         with_byte(at(Observed::guest_write, 0, 72), directed::buffer(0, 0) + 12 + 59, 0xEE)},
        {"StatusByte", CheckId::dma, "CTL-01",
         at_first(at(Observed::guest_write, kControl, 1),
                  [](const Observation& entry, const Pass& pass, GuestMemory& memory) {
                      memory.write(entry.guest, {1});
                      pass(entry);
                  })},
        {"BehindTheFrame", CheckId::dma, "DEV-12",
         with_byte(at(Observed::used_index, 0), directed::buffer(0, 0) + 72, 0)},
        {"FlagsOfUsedRing", CheckId::dma, "RNG-06",
         with_byte(at(Observed::used_index, 0), directed::used_ring(0), 1)},
        {"OtherSlotOfUsedRing", CheckId::dma, "DEV-12",
         with_byte(at(Observed::used_index, 0), directed::used_ring(0) + 4 + 80, 1)},
        {"RingOfQuietQueue", CheckId::dma, "DEV-12",
         with_byte(at(Observed::closed), directed::used_ring(6) + 4, 1)},
    };
}
INSTANTIATE_TEST_SUITE_P(Dma, RingSamples, testing::ValuesIn(dma_samples()),
                         [](const auto& row) { return std::string{row.param.name}; });

std::vector<Sample> other_samples() {
    return {
        {"OtherFlags", CheckId::notify, "RNG-03", with_value(at(Observed::available_flags, 1), 1)},
        {"FlagsNotRead", CheckId::notify, "COA-01",
         [](const Observation& entry, const Pass& pass, GuestMemory&) {
             if (entry.address != 1 ||
                 (entry.kind != Observed::available_flags && entry.kind != Observed::notify)) {
                 pass(entry);
             }
         }},
        {"FlagsWithoutChain", CheckId::notify, "RNG-03",
         followed_by(at(Observed::fetch, 1), Observed::available_flags, 1, 0)},
        {"NoNotify", CheckId::notify, "RNG-03", without(at(Observed::notify, 1))},
        {"NoOutcome", CheckId::count, "BEH-03", without(at(Observed::frame_end, 0))},
        {"OtherOutcome", CheckId::count, "BEH-03", with_value(at(Observed::frame_end, 0), 2)},
        {"SentWithoutLink", CheckId::count, "BEH-04", nullptr, "M-62"},
        {"NoLimiter", CheckId::registers, "DEV-08", nullptr, "no limiter"},
        {"LateLimiter", CheckId::registers, "DEV-08", nullptr, "late limiter"},
        {"SlowWire", CheckId::registers, "DEV-09", nullptr, "slow wire"},
        {"TurnOfTheQueues", CheckId::registers, "DEV-09", nullptr, "M-47"},
        {"BytesNotTold", CheckId::registers, "DEV-09", with_value(at(Observed::frame_sent, 1), 61)},
        {"NoStart", CheckId::queue, "QRC-01", nullptr, "no START"},
        {"SecondStart", CheckId::queue, "QRC-01", nullptr, "second START"},
        {"OrderOfReads", CheckId::queue, "QRC-01", nullptr, "HOST_STATE behind Q_STATE"},
        {"NoRate", CheckId::rate, "QRC-04", nullptr, "no rate"},
        {"WrongFloor", CheckId::rate, "QRC-04", nullptr, "wrong floor"},
        {"WrongBurst", CheckId::rate, "QRC-04", nullptr, "wrong burst"},
        {"RateAboveLink", CheckId::rate, "QOS-13", nullptr, "rate above the link"},
        {"NoRecordOfCommand", CheckId::trace, "TRC-01", nullptr, "no record of a command"},
    };
}
INSTANTIATE_TEST_SUITE_P(Other, RingSamples, testing::ValuesIn(other_samples()),
                         [](const auto& row) { return std::string{row.param.name}; });

/// `peek` gives one more than the right value.
struct Answer {
    std::uint32_t offset;
    std::string_view rule;
    friend void PrintTo(const Answer& each, std::ostream* out) { *out << each.offset; }
};
std::vector<Answer> answers() {
    std::vector<Answer> all = {
        {.offset = REG_QUEUE_BASE + REG_QUEUE_STRIDE + REG_Q_INFLIGHT, .rule = "queue registers"},
        {.offset = REG_QUEUE_BASE + REG_QUEUE_STRIDE + REG_Q_BYTES, .rule = "queue registers"},
        {.offset = REG_QUEUE_BASE + REG_QUEUE_STRIDE + REG_Q_AGE_US, .rule = "queue registers"},
        {.offset = REG_QUEUE_BASE + REG_QUEUE_STRIDE + REG_Q_THROTTLED, .rule = "DEV-08"}};
    for (std::uint32_t counter = 0; counter < 16; ++counter) {
        std::string_view rule = counter < 11 ? "BEH-03" : "BEH-04";
        if (counter == 11) {
            rule = "BEH-06";
        }
        all.push_back({.offset = 0x500 + (4 * counter), .rule = rule});
    }
    return all;
}
class RingAnswers : public testing::TestWithParam<Answer> {};
INSTANTIATE_TEST_SUITE_P(Registers, RingAnswers, testing::ValuesIn(answers()));

TEST_P(RingAnswers, WrongOneIsFound) {
    const std::uint32_t wrong = GetParam().offset;
    RingPlay play{{.habits = {.defect = {},
                              .seed = 0,
                              .part = 1,
                              .answer = [wrong](std::uint32_t offset, std::uint32_t value) {
                                  return offset == wrong ? value + 1 : value;
                              }}}};
    play_samples(play);
    expect_found(play.finish(), CheckId::count, GetParam().rule);
}

TEST(RingSample, CableChangesAFrame) {
    for (const bool lost : {false, true}) {
        RingPlay play{{.cable = [lost](std::vector<std::byte>& frame) {
            frame[20] ^= std::byte{1};
            return !lost;
        }}};
        play_samples(play);
        expect_found(play.finish(), CheckId::registers, lost ? "DEV-09" : "chains and DMA");
    }
}

/// Ten short frames whose bytes take 100 us, and a reset while they are read.
std::vector<nic::checks::Violation> play_many(std::string_view defect, bool reset) {
    RingPlay play{{.habits = {.defect = defect, .seed = 0, .part = 1}}};
    play.latency().set(1, DmaStep::data, 100'000);
    for (std::uint8_t i = 0; i < 10; ++i) {
        play.offer(1, numbered_frame(60, i));
    }
    play.card().ring_doorbell(1);
    play.run_for(1'000);
    if (reset) {
        play.card().request_reset();
        play.card().ring_doorbell(1);
    }
    play.run_for(500'000);
    return play.finish();
}

TEST(RingSample, OnePlaceMore) {
    EXPECT_EQ(lines_of(play_many({}, false)), "");
    expect_found(play_many("one place more", false), CheckId::chain, "DEV-07");
}

TEST(RingSample, FetchBehindAReset) {
    EXPECT_EQ(lines_of(play_many({}, true)), "");
    expect_found(play_many("fetch behind a reset", true), CheckId::chain, "QUE-06");
}

/// The host acts right before START of queue 2.
std::vector<nic::checks::Violation> play_race(bool reset, Edit tamper) {
    bool done = false;
    RingPlay play{{.tamper = std::move(tamper),
                   .before = [&done, reset](const nic::Access& access, nic::Stimulus& host) {
                       if (done || access.address != spec::queue_reg(2, REG_Q_CMD)) {
                           return;
                       }
                       done = true;
                       if (reset) {
                           host.request_reset();
                       } else {
                           host.set_host_enable(2, false);
                       }
                   }}};
    play.run_for(1'000'000);
    EXPECT_TRUE(done);
    return play.finish();
}

TEST(RingSample, RefusedCommand) {
    const std::uint32_t command = spec::queue_reg(2, REG_Q_CMD);
    for (const bool reset : {false, true}) {
        EXPECT_EQ(lines_of(play_race(reset, nullptr)), "");
        expect_found(play_race(reset, without(at(Observed::refused, command))), CheckId::queue,
                     "QUE-02");
        expect_found(play_race(reset, with_value(at(Observed::refused, command), reset ? 13 : 11)),
                     CheckId::queue, "QUE-02");
        expect_found(play_race(reset, with_value(at(Observed::refused, command), 0)),
                     CheckId::queue, "QUE-02");
    }
    RingPlay play{
        {.tamper = followed_by(at(Observed::write, command), Observed::refused, command, 13)}};
    expect_found(play.finish(), CheckId::queue, "QUE-02");
}

/// A command, then a reset while a frame holds the settings. No queue is on.
std::vector<nic::checks::Violation> play_reset(std::string_view defect) {
    RingPlay play{{.habits = {.defect = defect, .seed = 0, .part = 1}, .enabled = 0}};
    nic::checks::JudgedMachine& card = play.card();
    card.post_command(directed::worked_example());
    play.run_for(1'000'000);
    // After the first commit it holds a second one back.
    card.receive(packet(Flow::f1), card.now_ns(), defect == "defaults twice" ? 0 : 100'000);
    play.run_for(1'000);
    card.request_reset();
    play.run_for(1'000'000);
    return play.finish();
}

TEST(RingSample, HostReset) {
    EXPECT_EQ(lines_of(play_reset({})), "");
    expect_found(play_reset("no defaults"), CheckId::bank, "HRS-01");
    expect_found(play_reset("defaults twice"), CheckId::bank, "HRS-01");
    expect_found(play_reset("RESET_DONE too early"), CheckId::bank, "HRS-01");
    expect_found(play_reset("changed defaults"), CheckId::bank, "RST-03");
    expect_found(play_reset("no record of the reset"), CheckId::trace, "TRC-01");
}

TEST(RingSample, StepsOfTheGuestClock) {
    // A step of 1 ms passes, a longer one does not, and neither does a pass at the end of a
    // longer wait.
    for (const std::uint64_t step_ns : {1'000'000U, 1'000'001U, 0U}) {
        RingPlay play{{}};
        play.card().follow_guest_clock();
        if (step_ns == 0) {
            play.card().run_pass();
        } else {
            play.run_for(step_ns);
        }
        const auto found = play.card().finish();
        if (step_ns == 1'000'000) {
            EXPECT_EQ(lines_of(found), "");
        } else {
            expect_found(found, CheckId::registers, "BEH-05");
        }
    }
}

/// A call that no driver and no VMM makes.
struct Call {
    std::string_view name;
    std::function<void(RingPlay&)> make;
    friend void PrintTo(const Call& each, std::ostream* out) { *out << each.name; }
};
std::vector<Call> calls() {
    static std::vector<std::byte> bytes(0x2000);
    const auto set_ring = [](std::string_view name, auto change) {
        return Call{.name = name, .make = [change](RingPlay& play) {
                        nic::RingSetup ring = play.memory().ring(4);
                        change(ring);
                        play.card().set_ring(4, ring);
                    }};
    };
    const auto set_memory = [](std::string_view name,
                               const std::vector<nic::GuestRegion>& regions) {
        return Call{.name = name,
                    .make = [regions](RingPlay& play) { play.card().set_memory(regions); }};
    };
    return {
        set_ring("SizeIsNoPowerOfTwo", [](nic::RingSetup& ring) { ring.size = 255; }),
        set_ring("SizeIsZero", [](nic::RingSetup& ring) { ring.size = 0; }),
        set_ring("SizeIsTooLarge", [](nic::RingSetup& ring) { ring.size = 512; }),
        set_ring("DescriptorsAreNotAligned", [](nic::RingSetup& ring) { ring.descriptors += 8; }),
        set_ring("AvailableIsNotAligned", [](nic::RingSetup& ring) { ring.available += 1; }),
        set_ring("UsedIsNotAligned", [](nic::RingSetup& ring) { ring.used += 2; }),
        set_ring("DescriptorsOutside",
                 [](nic::RingSetup& ring) { ring.descriptors = GuestMemory::kBytes - 0xFF0; }),
        set_ring("AvailableOutside",
                 [](nic::RingSetup& ring) { ring.available = GuestMemory::kBytes - 516; }),
        set_ring("UsedOutside",
                 [](nic::RingSetup& ring) { ring.used = GuestMemory::kBytes - 2'052; }),
        set_memory("RegionsOverlap",
                   {{.address = 0x1000, .bytes = bytes}, {.address = 0x2FFF, .bytes = bytes}}),
        set_memory("RegionWithoutBytes", {{.address = 0x1000, .bytes = {}}}),
        set_memory("RegionBehindTheEnd", {{.address = ~std::uint64_t{0} - 0x1FFE, .bytes = bytes}}),
        {.name = "RingOfNoQueue",
         .make = [](RingPlay& play) { play.card().set_ring(9, play.memory().ring(4)); }},
        {.name = "DoorbellOfNoQueue", .make = [](RingPlay& play) { play.card().ring_doorbell(9); }},
        {.name = "RingOfARunningQueue",
         .make = [](RingPlay& play) { play.card().set_ring(0, play.memory().ring(0)); }},
        {.name = "FramesThatTakeTooLong", .make = [](RingPlay& play) {
             play.card().receive(numbered_frame(60, 1), play.card().now_ns(), 200'001);
         }}};
}
class RingCalls : public testing::TestWithParam<Call> {};
INSTANTIATE_TEST_SUITE_P(Limits, RingCalls, testing::ValuesIn(calls()),
                         [](const auto& row) { return std::string{row.param.name}; });

TEST_P(RingCalls, OutsideItsLimitsFails) {
    RingPlay play{{.enabled = 1}};
    GetParam().make(play);
    expect_found(play.finish(), CheckId::harness, "stimulus");
}

TEST(RingSample, CallsAtTheirLimitsPass) {
    RingPlay play{{.enabled = 1}};
    nic::RingSetup ring = play.memory().ring(4);
    ring.descriptors = GuestMemory::kBytes - 0x1000;
    ring.size = 1;
    play.card().set_ring(4, ring);
    ring.size = 256;
    play.card().set_ring(4, ring);
    ring.available = GuestMemory::kBytes - 518;
    play.card().set_ring(4, ring);
    ring.used = GuestMemory::kBytes - 2'056;
    play.card().set_ring(4, ring);
    play.card().receive(numbered_frame(60, 1), play.card().now_ns(), 200'000);
    EXPECT_EQ(lines_of(play.finish()), "");
}

TEST(RingSample, PassesWithoutAChange) {
    RingPlay play{{}};
    play_samples(play);
    EXPECT_EQ(lines_of(play.finish()), "");
}

}  // namespace
}  // namespace rehearsal
