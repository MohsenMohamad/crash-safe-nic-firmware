#include "host/random/replay.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

#include "host/checks/limits.hpp"
#include "host/random/driver.hpp"
#include "host/random/operation.hpp"
#include "host/random/tests/printing.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"

namespace nic::random {
namespace {

constexpr std::uint64_t kFeatures = 0x1'0042'0000;

/// Every kind of operation, each with a value at its limit.
Replay example() {
    const std::vector<Action> actions = {
        SendCommand{.bytes = {4, 0, 3, 0}},
        SendCommand{.bytes = ByteString(checks::kLargestFrame, 0xAB)},
        SendFrame{
            .bytes = {}, .delay_ns = 0, .classify_ns = checks::longest_dma_ns(Profile::small)},
        SendFrame{.bytes = {0, 0xFF, 0}, .delay_ns = 1'000'000'000, .classify_ns = 0},
        SetLink{.up = true, .rate_kbit = 0xFFFFFFFF},
        SetLink{.up = false, .rate_kbit = 0},
        ReadConfig{},
        RaiseEvent{.event = EVENT_TIMER},
        RaiseQueue{.queue = 4},
        LoseNext{.event = EVENT_CTRL},
        HoldGeneration{.on = true},
        HoldGeneration{.on = false},
        Wait{},
    };
    Episode episode{
        .beginning = {.features = kFeatures, .time_us = 0xFFFFFFFF, .tbl_gen = 1, .cc_seq = 2},
        .operations = {}};
    for (const Action& action : actions) {
        const std::uint64_t id = 2 * episode.operations.size();
        episode.operations.push_back(
            {.id = id, .action = action, .place = {}, .run_ns = 1'000'000'000 - id});
    }
    episode.operations.at(0).place = {.access = 1, .after = false};
    episode.operations.at(2).place = {.access = 1'000'000, .after = true};
    const std::uint64_t steps = episode.operations.size();
    return {.identity = {.commit = "0123456789abcdef", .build = "fedcba"},
            .profile = Profile::small,
            .seed = ~std::uint64_t{0},
            .episodes = {{.episode = episode, .steps = steps, .hash = ~std::uint64_t{0}},
                         {.episode = {.beginning = {.features = kFeatures}, .operations = {}},
                          .steps = 0,
                          .hash = 0}},
            .ending = Ending::fail,
            .failure = {.check = "CHK-HOST", .rule = "CTL-14", .field = "word at 4"}};
}

/// The same with the operations of a card with queues.
Replay example_with_queues() {
    Replay replay = example();
    replay.scope = Scope::queues;
    const std::uint32_t control = 4;
    const std::vector<Action> actions = {
        OfferChains{.queue = control,
                    .copies = 1,
                    .cause = kLastCause,
                    .variant = 0xFFFFFFFF,
                    .kick = false,
                    .pieces = {{.size = 0, .writable = false},
                               {.size = kBufferBytes, .writable = false},
                               {.size = 1, .writable = true}},
                    .bytes = {4, 0, 1, 0}},
        OfferChains{.queue = 0,
                    .copies = kMostEntries,
                    .pieces = {{.size = 1, .writable = true}},
                    .bytes = {}},
        RingDoorbell{.queue = control},
        SetQuiet{.queue = 1, .on = true},
        SetEnable{.queue = 2, .on = true, .repair = false},
        SetEnable{.queue = 3, .on = false, .repair = true},
        RequestReset{},
        BringUp{.features = kFeatures, .left_off = 0x1F},
        Stick{.chain = ~std::uint64_t{0}, .step = DmaStep::data},
        FinishDma{.chain = 0, .step = DmaStep::index},
        LoseNext{.event = EVENT_QUEUE},
        Wait{},
    };
    replay.episodes.front().episode.operations.clear();
    for (const Action& action : actions) {
        replay.episodes.front().episode.operations.push_back(
            {.id = 1, .action = action, .place = Place{.access = 3, .after = true}, .run_ns = 0});
    }
    replay.episodes.front().steps = actions.size();
    replay.episodes.front().episode.beginning.rings = {
        .entries = kFewestEntries, .base = 0xFFFF, .latencies = 0xFFFFFFFF};
    replay.episodes.back().episode.beginning.rings = RingPlan{.entries = 8};
    return replay;
}

/// And the one that only a card with coalescing has.
Replay example_with_coalescing() {
    Replay replay = example_with_queues();
    replay.scope = Scope::coalescing;
    auto& operations = replay.episodes.front().episode.operations;
    operations.push_back(
        {.id = 1, .action = ExpireCoalescing{.queue = 3}, .place = {}, .run_ns = 0});
    replay.episodes.front().steps = operations.size();
    return replay;
}

/// The last line of a file for these lines, with the right checksum. So the reader has to
/// find what is wrong with the lines themselves.
std::string closed(const std::string& lines) {
    return lines + ending_line(lines, Ending::pass, {});
}

std::string replaced(std::string text, std::string_view from, std::string_view to) {
    const std::size_t place = text.find(from);
    EXPECT_NE(place, std::string::npos) << from;
    return text.replace(place, from.size(), to);
}

std::string small_file(std::string_view operation) {
    return closed(header_line({.commit = "a", .build = "b"}, Profile::small, 1) +
                  episode_line({.features = kFeatures}) + std::string{operation} +
                  episode_end_line(1, 2));
}

std::string problem(const std::string& text) {
    const auto replay = parse_replay(text);
    return replay ? "none" : replay.error();
}

TEST(Replay, ComesBackAsItWasWritten) {
    for (const Replay& replay : {example(), example_with_queues(), example_with_coalescing()}) {
        const std::string text = to_text(replay);
        const auto read = parse_replay(text);
        ASSERT_TRUE(read) << read.error();
        EXPECT_EQ(*read, replay);
        EXPECT_EQ(to_text(*read), text);
    }
}

/// Files from before the queues stay readable, and their version stays the first one.
TEST(Replay, HasAVersionForEachKindOfCard) {
    EXPECT_TRUE(to_text(example()).starts_with(R"({"replay":1,)"));
    EXPECT_TRUE(to_text(example_with_queues()).starts_with(R"({"replay":2,)"));
    EXPECT_TRUE(to_text(example_with_coalescing()).starts_with(R"({"replay":3,)"));
    const std::string old =
        R"({"replay":1,"commit":"a","build":"b","profile":"small","seed":1}
{"features":"0000000100420000","time_us":0,"tbl_gen":0,"cc_seq":0}
{"id":0,"run_ns":5,"op":"command","size":4,"bytes":"040001"}
{"steps":1,"hash":"0000000000000000"}
)";
    const auto read = parse_replay(closed(old));
    ASSERT_TRUE(read) << read.error();
    EXPECT_EQ(read->scope, Scope::settings);
    EXPECT_FALSE(read->episodes.front().episode.beginning.rings);
}

TEST(Replay, KnowsEachEnding) {
    for (const Ending ending : {Ending::pass, Ending::error, Ending::crash}) {
        Replay replay = example();
        replay.ending = ending;
        replay.failure = {};
        EXPECT_EQ(parse_replay(to_text(replay)), replay);
    }
}

TEST(Replay, IsErrorAtEachLengthButTheWholeOne) {
    Replay replay = example();
    replay.episodes.front().episode.operations.at(1) = {
        .id = 2, .action = Wait{}, .place = {}, .run_ns = 0};
    const std::string text = to_text(replay);
    for (std::size_t size = 0; size < text.size(); ++size) {
        ASSERT_FALSE(parse_replay(std::string_view{text}.substr(0, size))) << size;
    }
}

TEST(Replay, IsErrorAfterEachSingleDamagedByte) {
    const std::string text = small_file(
        "{\"id\":7,\"run_ns\":3000,\"before_access\":17,\"op\":\"command\",\"size\":8,"
        "\"bytes\":\"0101\"}\n");
    ASSERT_TRUE(parse_replay(text));
    for (std::size_t place = 0; place < text.size(); ++place) {
        // One bit, and a byte that no line has.
        for (const auto damaged : {static_cast<char>(text[place] ^ 1), '\0'}) {
            std::string copy = text;
            copy[place] = damaged;
            ASSERT_FALSE(parse_replay(copy)) << place;
        }
    }
}

struct Damage {
    std::string name;
    std::string file;
    std::string problem;  ///< The message, or a part of it.
};
void PrintTo(const Damage& damage, std::ostream* out) { *out << damage.name; }

std::vector<Damage> damages() {
    const std::string wait = std::string{R"({"id":0,"run_ns":0,"op":"wait"})"} + "\n";
    const std::string good = small_file(wait);
    const std::string body = good.substr(0, good.rfind("{\"end\""));
    const auto operation = [&](std::string_view fields) {
        return small_file(R"({"id":0,"run_ns":0,)" + std::string{fields} + "}\n");
    };
    const auto with_queues = [&](std::string_view fields, const RingPlan& rings = {.entries = 8}) {
        return closed(header_line({.commit = "a", .build = "b"}, Profile::small, 1, Scope::queues) +
                      episode_line({.features = kFeatures, .rings = rings}) +
                      R"({"id":0,"run_ns":0,)" + std::string{fields} + "}\n" +
                      episode_end_line(1, 2));
    };
    const auto chain = [&](std::string_view queue, std::string_view cause, std::string_view pieces,
                           std::string_view bytes = "\"size\":0") {
        return with_queues(std::format(
            R"("op":"offer","queue":{},"copies":1,"cause":{},"variant":0,"kick":1,"pieces":"{}",{},"bytes":"")",
            queue, cause, pieces, bytes));
    };
    return {
        {"no_replay_file", "some text\n", "line 1: no JSON object"},
        {"other_json", "{\"seed\":1}\n", "line 1: no replay file"},
        {"next_version", replaced(good, "\"replay\":1", "\"replay\":4"), "version 4 is unknown"},
        {"unknown_profile", replaced(good, "small", "large"), "profile: large is unknown"},
        // Queue 5 and 200 us exist in the primary profile only.
        {"queue_of_the_other_profile", operation(R"("op":"raise_queue","queue":5)"),
         "queue: 5 is not in 0 to 4"},
        {"time_of_the_other_profile",
         operation(R"("op":"frame","delay_ns":0,"classify_ns":200000,"size":0,"bytes":"")"),
         "classify_ns: 200000 is not in 0 to 4000"},
        {"more_bytes_than_the_size", operation(R"("op":"command","size":2,"bytes":"010203")"),
         "6 digits do not fit size 2"},
        {"half_a_byte", operation(R"("op":"command","size":2,"bytes":"010")"),
         "3 digits do not fit size 2"},
        {"no_digits", operation(R"("op":"command","size":2,"bytes":"01zz")"), "no hexadecimal"},
        {"command_too_short", operation(R"("op":"command","size":1,"bytes":"01")"),
         "size: 1 is not in 2"},
        {"command_too_long", operation(R"("op":"command","size":65536,"bytes":"01")"),
         "size: 65536 is not in"},
        {"size_beyond_64_bits",
         operation(R"("op":"command","size":18446744073709551618,"bytes":"01")"),
         "size: no number"},
        {"negative_number", operation(R"("op":"raise_queue","queue":-1)"), "queue: no number"},
        {"unknown_operation", operation(R"("op":"restart")"), "op: restart is unknown"},
        {"reset_without_queues", operation(R"("op":"reset")"), "version 1 has no such operation"},
        {"command_without_a_chain", with_queues(R"("op":"command","size":2,"bytes":"0101")"),
         "version 2 has no such operation"},
        {"timer_without_coalescing", with_queues(R"("op":"expire","queue":1)"),
         "version 2 has no such operation"},
        {"lost_queue_event_without_queues", operation(R"("op":"lose","event":2)"),
         "event: 2 is not possible here"},
        {"no_rings", replaced(good, "\"replay\":1", "\"replay\":2"), "ring_entries is missing"},
        {"ring_too_long", with_queues(R"("op":"wait")", {.entries = 16}),
         "ring_entries: 16 is not in 4 to 8"},
        {"ring_of_no_power_of_two", with_queues(R"("op":"wait")", {.entries = 6}),
         "no power of two"},
        {"chain_of_an_unknown_queue", chain("5", "0", "w100"), "queue: 5 is not in 0 to 4"},
        {"unknown_cause", chain("0", "8", "w100"), "cause: 8 is not in 0 to 7"},
        {"word_that_is_no_descriptor", chain("0", "0", "w100 x5"), "'x5' is no descriptor"},
        {"no_descriptor", chain("0", "0", ""), "no legal chain"},
        {"chain_that_no_driver_offers", chain("0", "0", "r100"), "no legal chain"},
        {"more_bytes_than_the_chain", chain("4", "0", "r2 w1", "\"size\":3"), "no legal chain"},
        {"unknown_step", with_queues(R"("op":"stick","chain":0,"step":4)"),
         "step: 4 is not in 0 to 3"},
        {"impossible_negotiation",
         with_queues(R"("op":"start","negotiated":"0000000000000000","left_off":0)"),
         "negotiated: a driver cannot"},
        {"lost_timer", operation(R"("op":"lose","event":5)"), "is not possible here"},
        {"link_too_slow", operation(R"("op":"link","up":1,"rate_kbit":999999)"), "rate_kbit"},
        {"held_inside_a_pass", operation(R"("before_access":1,"op":"hold","on":1)"),
         "between passes only"},
        {"access_zero", operation(R"("before_access":0,"op":"wait")"), "before_access: 0 is not"},
        {"unknown_field", operation(R"("op":"wait","more":1)"), "a field is unknown"},
        {"repeated_field", operation(R"("op":"wait","op":"wait")"), "repeated"},
        {"leading_zero", replaced(good, "\"seed\":1", "\"seed\":01"), "a field is unknown"},
        {"impossible_features", replaced(good, "0000000100420000", "0000000100420001"),
         "features: a driver cannot"},
        {"missing_operation", closed(replaced(body, wait, "")), "steps: not the number"},
        {"operation_outside", closed(header_line({}, Profile::small, 1) + wait),
         "outside of an episode"},
        {"episode_inside", closed(replaced(body, wait, episode_line({.features = kFeatures}))),
         "before the end of the last one"},
        {"no_episode", closed(header_line({}, Profile::small, 1)), "before the end of an episode"},
        {"wrong_checksum", body + ending_line(body + "x", Ending::pass, {}), "checksum is wrong"},
        {"something_behind", good + "\n", "follows the ending"},
        {"cut_behind_a_line", body, "it has no ending"},
    };
}

class Damaged : public testing::TestWithParam<Damage> {};
INSTANTIATE_TEST_SUITE_P(Each, Damaged, testing::ValuesIn(damages()),
                         testing::PrintToStringParamName());

TEST_P(Damaged, IsNamed) {
    EXPECT_NE(problem(GetParam().file).find(GetParam().problem), std::string::npos)
        << problem(GetParam().file);
}

TEST(Replay, SmallFileMayAskForLittleMemory) {
    // Zeros are not written, so each of these lines asks for 64 KiB.
    std::string lines = header_line({}, Profile::small, 1) + episode_line({.features = kFeatures});
    const std::string big = R"({"id":0,"run_ns":0,"op":"command","size":65535,"bytes":""})";
    constexpr std::uint64_t kLines = 4'100;
    for (std::uint64_t i = 0; i < kLines; ++i) {
        lines += big + "\n";
    }
    EXPECT_NE(problem(closed(lines + episode_end_line(kLines, 0))).find("more than 256 MiB"),
              std::string::npos);
}

TEST(CloseAfterCrash, KeepsTheLastEpisode) {
    const Replay replay = example();
    std::string text = header_line(replay.identity, replay.profile, replay.seed);
    for (const RecordedEpisode& recorded : replay.episodes) {
        text += episode_line(recorded.episode.beginning);
        text += operation_line(recorded.episode.operations.empty()
                                   ? Operation{.id = 9, .action = Wait{}, .place = {}, .run_ns = 0}
                                   : recorded.episode.operations.front());
    }
    // The program ended while it wrote this line.
    const std::string file =
        close_unfinished(text + R"({"id":10,"run)", Ending::crash).value_or("");
    const auto read = parse_replay(file);
    ASSERT_TRUE(read) << read.error();
    EXPECT_EQ(read->ending, Ending::crash);
    ASSERT_EQ(read->episodes.size(), 1);
    ASSERT_EQ(read->episodes.front().steps, 1);
    EXPECT_EQ(read->episodes.front().episode.operations.front().id, 9);
}

TEST(CloseUnfinished, NeedsAnEpisode) {
    EXPECT_FALSE(close_unfinished("", Ending::crash));
    EXPECT_FALSE(close_unfinished(header_line({}, Profile::small, 1), Ending::crash));
}

TEST(Foreign, NeedsTheSameSource) {
    const Identity program{.commit = "abc", .build = "1"};
    // Another compiler, but the same source.
    EXPECT_FALSE(foreign({.commit = "abc", .build = "2"}, program));
    EXPECT_TRUE(foreign({.commit = "abd", .build = "2"}, program));
    // Local changes can differ, unless it is the same file.
    const Identity changed{.commit = "abc+", .build = "1"};
    EXPECT_TRUE(foreign({.commit = "abc+", .build = "2"}, changed));
    EXPECT_FALSE(foreign(changed, changed));
    EXPECT_TRUE(foreign({.commit = "unknown", .build = "2"}, {.commit = "unknown", .build = "1"}));
}

}  // namespace
}  // namespace nic::random
