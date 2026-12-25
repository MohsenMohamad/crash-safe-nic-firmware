#include "host/random/replay.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

#include "host/checks/limits.hpp"
#include "host/random/operation.hpp"
#include "host/random/tests/printing.hpp"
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
    const Replay replay = example();
    const std::string text = to_text(replay);
    const auto read = parse_replay(text);
    ASSERT_TRUE(read) << read.error();
    EXPECT_EQ(*read, replay);
    EXPECT_EQ(to_text(*read), text);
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
    return {
        {"no_replay_file", "some text\n", "line 1: no JSON object"},
        {"other_json", "{\"seed\":1}\n", "line 1: no replay file"},
        {"next_version", replaced(good, "\"replay\":1", "\"replay\":2"), "version 2 is unknown"},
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
        {"unknown_operation", operation(R"("op":"reset")"), "op: reset is unknown"},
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
