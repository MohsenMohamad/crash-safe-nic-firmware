#include "host/random/command_line.hpp"

#include <gtest/gtest.h>
#include <unistd.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "host/random/campaign.hpp"
#include "host/random/identity.hpp"
#include "host/random/recording.hpp"
#include "host/random/replay.hpp"
#include "host/random/tests/flaws.hpp"
#include "host/random/tests/printing.hpp"
#include "host/random/tests/stand_in_capture.hpp"

namespace nic::random {
namespace {

std::string read(const std::filesystem::path& path) {
    std::ifstream stream{path, std::ios::binary};
    return {std::istreambuf_iterator<char>{stream}, {}};
}
void write(const std::filesystem::path& path, std::string_view text) {
    std::ofstream{path, std::ios::binary} << text;
}

/// Sets NICT_TIME_SCALE for as long as this object lives. Each test is a process.
class Scale {
  public:
    // NOLINTNEXTLINE(concurrency-mt-unsafe): this test has one thread
    explicit Scale(const char* value) { ::setenv("NICT_TIME_SCALE", value, 1); }
    // NOLINTNEXTLINE(concurrency-mt-unsafe): this test has one thread
    ~Scale() { ::unsetenv("NICT_TIME_SCALE"); }
    Scale(const Scale&) = delete;
    Scale& operator=(const Scale&) = delete;
    Scale(Scale&&) = delete;
    Scale& operator=(Scale&&) = delete;
};

std::string name_of(Flaw flaw) {
    const auto* const found =
        std::ranges::find(kFlaws, flaw, &std::pair<std::string_view, Flaw>::second);
    return std::string{found->first};
}

/// What random_rehearsal wants in front of a flaw.
std::string prefix_of(Scope scope) {
    return scope == Scope::settings ? "" : std::string{name(scope)} + "/";
}

/// Runs the command with a directory of its own, because tests run side by side.
class CommandLine : public testing::Test {
  protected:
    struct Result {
        int code = -1;
        std::string output;

        [[nodiscard]] bool says(std::string_view text) const { return output.contains(text); }
    };

    void SetUp() override {
        const auto* const test = testing::UnitTest::GetInstance()->current_test_info();
        directory_ = std::filesystem::path{testing::TempDir()} /
                     std::format("random-host-{}-{}", test->name(), ::getpid());
        std::filesystem::remove_all(directory_);
        std::filesystem::create_directories(directory_);
    }
    void TearDown() override { std::filesystem::remove_all(directory_); }

    static Result command(Flaw flaw, std::vector<std::string> words,
                          Scope scope = Scope::settings) {
        const std::vector<std::string_view> arguments{words.begin(), words.end()};
        std::ostringstream out;
        Result result;
        result.code =
            run_command_line(arguments,
                             {.make = with(flaw, scope),
                              .start = {RANDOM_REHEARSAL, prefix_of(scope) + name_of(flaw)},
                              .scope = scope,
                              .make_capture = make_text_capture},
                             out);
        result.output = out.str();
        return result;
    }
    /// `run` in the small profile, with these words behind it.
    [[nodiscard]] Result run(Flaw flaw, const std::vector<std::string>& more,
                             Scope scope = Scope::settings) const {
        std::vector<std::string> words = {"run",      "--profile", "small", "--output",
                                          directory_, "--jobs",    "2"};
        words.insert(words.end(), more.begin(), more.end());
        return command(flaw, words, scope);
    }
    [[nodiscard]] std::filesystem::path file(std::string_view seed, std::string_view name) const {
        return directory_ / seed / name;
    }

  private:
    std::filesystem::path directory_;
};

/// The run is not long enough for the minimums, so it is an ERROR in itself.
TEST_F(CommandLine, GivesEqualRecordsForSeed17InTwoPrograms) {
    const Result result = run(Flaw::none, {"--seeds", "17", "--steps", "1500", "--record"});
    EXPECT_FALSE(result.says("first failure: seed")) << result.output;
    const auto replay = parse_replay(read(file("small-17", kRecordFile)));
    ASSERT_TRUE(replay) << replay.error();
    // Here the second program is another one, so its build ID differs.
    auto repeated = parse_replay(read(file("small-17-again", kRecordFile)));
    ASSERT_TRUE(repeated) << repeated.error();
    EXPECT_NE(repeated->identity.build, replay->identity.build);
    repeated->identity = replay->identity;
    EXPECT_EQ(*repeated, *replay);
    EXPECT_EQ(replay->ending, Ending::pass);
    // And the file gives this record again.
    const Result again = command(Flaw::none, {"replay", file("small-17", kRecordFile)});
    EXPECT_EQ(again.code, 0) << again.output;
    EXPECT_TRUE(again.says("1500 steps")) << again.output;
}

TEST_F(CommandLine, FindsARecordThatDependsOnTheAddressLayout) {
    const Result result = run(Flaw::address, {"--seeds", "17", "--steps", "50"});
    EXPECT_EQ(result.code, 2);
    EXPECT_TRUE(result.says("another record in another process")) << result.output;
}

TEST_F(CommandLine, IsErrorWithTooLittleCoverage) {
    const Result result = run(Flaw::none, {"--seeds", "257", "--steps", "300"});
    EXPECT_EQ(result.code, 2);
    EXPECT_TRUE(result.says("PASS seed 257")) << result.output;
    EXPECT_TRUE(result.says("missing drops with LENGTH")) << result.output;
    EXPECT_TRUE(result.says("missing X-01")) << result.output;
}

TEST_F(CommandLine, IsErrorWithoutSteps) {
    const Result result = run(Flaw::none, {"--seeds", "257", "--steps", "0"});
    EXPECT_EQ(result.code, 2);
    EXPECT_TRUE(result.says("no step was executed")) << result.output;
}

TEST_F(CommandLine, FailsAfterACrashAndKeepsTheOperations) {
    const Result result = run(Flaw::crash, {"--seeds", "257"});
    EXPECT_EQ(result.code, 1);
    EXPECT_TRUE(result.says("FAIL seed 257")) << result.output;
    EXPECT_TRUE(result.says("crash: ended by signal 6")) << result.output;
    const std::filesystem::path path = file("small-257", kReplayFile);
    const auto replay = parse_replay(read(path));
    ASSERT_TRUE(replay) << replay.error();
    EXPECT_EQ(replay->ending, Ending::crash);
    EXPECT_FALSE(std::filesystem::exists(file("small-257", kRunningFile)));
    // The last operation is the one that does it.
    const Result again = command(Flaw::crash, {"replay", path});
    EXPECT_EQ(again.code, 1);
    EXPECT_TRUE(again.says("crash: ended by signal 6")) << again.output;
    EXPECT_EQ(command(Flaw::none, {"replay", path}).code, 2);
}

/// The step hangs for ever, so the scale only shortens the test.
TEST_F(CommandLine, FailsAtTheDeadlineOfAStep) {
    const Scale scale{"0.02"};
    const Result result = run(Flaw::hang, {"--seeds", "257"});
    EXPECT_EQ(result.code, 1);
    EXPECT_TRUE(result.says("a step did not end before its deadline")) << result.output;
    const std::filesystem::path path = file("small-257", kReplayFile);
    const auto replay = parse_replay(read(path));
    ASSERT_TRUE(replay) << replay.error();
    EXPECT_EQ(replay->ending, Ending::crash);
    EXPECT_EQ(command(Flaw::hang, {"replay", path}).code, 1);
}

TEST_F(CommandLine, IsErrorAtTheTimeLimitOfTheWholeSeed) {
    const Result result = run(Flaw::hang, {"--seeds", "257", "--time-limit", "1"});
    EXPECT_EQ(result.code, 2);
    EXPECT_TRUE(result.says("stopped after the time limit")) << result.output;
    const auto replay = parse_replay(read(file("small-257", kReplayFile)));
    ASSERT_TRUE(replay) << replay.error();
    EXPECT_EQ(replay->ending, Ending::error);
}

TEST_F(CommandLine, IsErrorAfterAnExceptionOfTheTestBench) {
    // A file in the place of the directory of this seed.
    write(file("", "small-31"), "x");
    const Result alone = run(Flaw::none, {"--seeds", "31", "--steps", "10"});
    EXPECT_EQ(alone.code, 2);
    EXPECT_TRUE(alone.says("the test bench threw an exception")) << alone.output;
    // The failure of another seed counts more.
    const Result both = run(Flaw::crash, {"--seeds", "257,31"});
    EXPECT_EQ(both.code, 1);
    EXPECT_TRUE(both.says("ERROR seed 31")) << both.output;
}

TEST_F(CommandLine, RefusesAWrongTimeScale) {
    for (const char* const wrong : {"", "0", "-1", "nan", "2x"}) {
        const Scale scale{wrong};
        const Result result = run(Flaw::none, {"--seeds", "31", "--steps", "10"});
        EXPECT_EQ(result.code, 2);
        EXPECT_TRUE(result.says("NICT_TIME_SCALE cannot be")) << result.output;
    }
}

TEST_F(CommandLine, FailsAndShrinksAndReplays) {
    const Result result = run(Flaw::sticky_overflow, {"--seeds", "257"});
    EXPECT_EQ(result.code, 1) << result.output;
    EXPECT_TRUE(result.says("first failure: seed 257 small: CHECK")) << result.output;
    for (const std::string_view name : {kReplayFile, kShrunkFile}) {
        const std::filesystem::path path = file("small-257", name);
        const Result again = command(Flaw::sticky_overflow, {"replay", path});
        EXPECT_EQ(again.code, 1) << again.output;
        EXPECT_TRUE(again.says("the recorded failure")) << again.output;
        // The same program must fail again, so this is no good news.
        EXPECT_EQ(command(Flaw::none, {"replay", path}).code, 2);
        // Another flaw in the same episode does not count as the recorded one.
        EXPECT_FALSE(command(Flaw::shown_shadow, {"replay", path}).says("the recorded failure"));
    }
}

/// The first episode begins at another time than the last one.
TEST_F(CommandLine, SavesTheLastEpisodeOfAReplay) {
    (void)run(Flaw::none, {"--seeds", "17", "--steps", "1500", "--record"});
    const std::filesystem::path path = file("small-17", kRecordFile);
    const auto replay = parse_replay(read(path));
    ASSERT_TRUE(replay) << replay.error();
    ASSERT_GT(replay->episodes.size(), 1);
    const Result result = command(Flaw::none, {"replay", path, "--save", file("saved", "")});
    EXPECT_EQ(result.code, 0) << result.output;
    const std::string registers = read(file("saved", kRegistersFile));
    EXPECT_TRUE(registers.starts_with(R"({"number":0,"time_ns":0,"kind":"cpu_start",)"));
    EXPECT_EQ(registers.rfind(R"("number":0,)"), 1) << "more than one episode";
    EXPECT_TRUE(registers.ends_with(R"("kind":"closed","address":0,"value":0,"guest":0})"
                                    "\n"));
    EXPECT_EQ(std::filesystem::file_size(file("saved", kRetainedFile)), 8192);
}

/// The process ends in the middle of a pass. What happened before is there.
TEST_F(CommandLine, SavesWhatACrashLeaves) {
    (void)run(Flaw::crash, {"--seeds", "257"});
    const std::filesystem::path path = file("small-257", kReplayFile);
    const Result result = command(Flaw::crash, {"replay", path, "--save", file("saved", "")});
    EXPECT_EQ(result.code, 1) << result.output;
    const std::string registers = read(file("saved", kRegistersFile));
    EXPECT_TRUE(registers.ends_with("}\n"));
    EXPECT_FALSE(registers.contains("closed"));
    EXPECT_EQ(std::filesystem::file_size(file("saved", kRetainedFile)), 8192);
}

/// The words of a line behind `"name":`.
std::string field(std::string_view line, std::string_view name) {
    const std::string start = std::format("\"{}\":", name);
    const std::size_t begin = line.find(start) + start.size();
    return std::string{line.substr(begin, line.find_first_of(",}", begin) - begin)};
}

/// The frames of the record, as the stand-in for the capture writes them, but without the
/// length of a received one, which the record does not have.
std::vector<std::string> frames_of_the_record(const std::string& registers) {
    std::vector<std::string> frames;
    std::istringstream lines{registers};
    for (std::string line; std::getline(lines, line);) {
        const std::string kind = field(line, "kind");
        if (kind == "\"classify_begin\"") {
            frames.push_back("classify_begin " + field(line, "time_ns"));
        } else if (kind == "\"frame_sent\"") {
            frames.push_back("frame_sent " + field(line, "time_ns") + " " + field(line, "value"));
        }
    }
    return frames;
}

TEST_F(CommandLine, CapturesTheFramesOfAReplay) {
    (void)run(Flaw::none, {"--seeds", "17", "--steps", "1500", "--record"}, Scope::queues);
    const std::filesystem::path path = file("small-17", kRecordFile);
    const Result without = command(Flaw::none, {"replay", path}, Scope::queues);
    const Result result = command(
        Flaw::none, {"replay", path, "--save", file("saved", ""), "--capture", file("", "wire")},
        Scope::queues);
    EXPECT_EQ(result.code, 0) << result.output;
    const auto hash = [](const Result& each) {
        return each.output.substr(each.output.find("hash"), 23);
    };
    EXPECT_EQ(hash(result), hash(without));

    std::vector<std::string> captured;
    std::istringstream lines{read(file("", "wire"))};
    for (std::string line; std::getline(lines, line);) {
        const bool arrives = line.starts_with("classify_begin");
        captured.push_back(arrives ? line.substr(0, line.rfind(' ')) : line);
    }
    EXPECT_EQ(captured, frames_of_the_record(read(file("saved", kRegistersFile))));
    for (const std::string_view kind : {"classify_begin", "frame_sent"}) {
        EXPECT_TRUE(std::ranges::any_of(captured, [&](const std::string& line) {
            return line.starts_with(kind);
        })) << kind;
    }
}

TEST_F(CommandLine, CapturesWhatACrashLeaves) {
    (void)run(Flaw::crash, {"--seeds", "257"});
    const std::filesystem::path path = file("small-257", kReplayFile);
    const Result result = command(Flaw::crash, {"replay", path, "--capture", file("", "wire")});
    EXPECT_EQ(result.code, 1) << result.output;
    EXPECT_TRUE(read(file("", "wire")).starts_with("classify_begin"));
}

TEST_F(CommandLine, RefusesACaptureThatTheCardCannotWrite) {
    (void)run(Flaw::none, {"--seeds", "17", "--steps", "20", "--record"});
    const std::string path = file("small-17", kRecordFile);
    const std::string wire = file("", "wire");
    const std::vector<std::string_view> words = {"replay", path, "--capture", wire};
    std::ostringstream out;
    EXPECT_EQ(run_command_line(
                  words, {.make = with(Flaw::none), .start = {RANDOM_REHEARSAL, "none"}}, out),
              2);
    EXPECT_TRUE(out.str().contains("cannot write a packet capture")) << out.str();
    EXPECT_FALSE(std::filesystem::exists(wire));
}

TEST_F(CommandLine, ComparesNothingWithAnotherProgram) {
    const Result result = run(Flaw::sticky_overflow, {"--seeds", "257"});
    const std::filesystem::path path = file("small-257", kShrunkFile);
    auto replay = parse_replay(read(path));
    ASSERT_TRUE(replay) << replay.error();
    replay->identity = {.commit = "0123", .build = "4567"};
    write(path, to_text(*replay));
    const Result refused = command(Flaw::none, {"replay", path});
    EXPECT_EQ(refused.code, 2);
    EXPECT_TRUE(refused.says("the file is from commit 0123")) << refused.output;
    // After a repair, the old file passes.
    EXPECT_EQ(command(Flaw::none, {"replay", path, "--other-program"}).code, 0);
    EXPECT_EQ(command(Flaw::sticky_overflow, {"replay", path, "--other-program"}).code, 1);
}

/// The version of a file says what its card has. A card that has more reads it too.
TEST_F(CommandLine, AsksForACardWithTheScopeOfTheFile) {
    constexpr std::array kScopes = {Scope::settings, Scope::queues, Scope::coalescing};
    for (const Scope scope : kScopes) {
        const std::filesystem::path directory = file(name(scope), "");
        const Result result = command(Flaw::none,
                                      {"run", "--profile", "small", "--output", directory,
                                       "--seeds", "17", "--steps", "300", "--record"},
                                      scope);
        EXPECT_TRUE(result.says("PASS seed 17 small")) << result.output;
        const std::filesystem::path path = directory / "small-17" / kRecordFile;
        EXPECT_EQ(command(Flaw::none, {"replay", path}, scope).code, 0) << name(scope);

        auto replay = parse_replay(read(path));
        ASSERT_TRUE(replay) << replay.error();
        EXPECT_EQ(replay->scope, scope);
        replay->identity = {.commit = "0123", .build = "4567"};
        write(path, to_text(*replay));
        for (const Scope other : kScopes) {
            const Result again = command(Flaw::none, {"replay", path, "--other-program"}, other);
            EXPECT_EQ(again.code, other >= scope ? 0 : 2) << name(other) << ": " << again.output;
            EXPECT_EQ(again.says(std::format("the file needs a card with part {}", part_of(scope))),
                      other < scope);
        }
    }
}

TEST_F(CommandLine, RefusesAFileForAnotherProfileAndNoFile) {
    (void)run(Flaw::sticky_overflow, {"--seeds", "257"});
    const std::filesystem::path path = file("small-257", kReplayFile);
    const Result other = command(Flaw::none, {"replay", path, "--profile", "primary"});
    EXPECT_EQ(other.code, 2);
    EXPECT_TRUE(other.says("the file is for the profile small")) << other.output;
    const Result missing = command(Flaw::none, {"replay", path.string() + "x"});
    EXPECT_EQ(missing.code, 2);
    EXPECT_TRUE(missing.says("cannot read")) << missing.output;
}

TEST_F(CommandLine, RefusesWrongWords) {
    const std::vector<std::vector<std::string>> wrong = {
        {},
        {"start"},
        {"replay"},
        {"run", "file"},
        {"run", "--steps"},
        {"run", "--steps", "1x"},
        {"run", "--steps", "-1"},
        {"run", "--jobs", "0"},
        {"run", "--time-limit", "0"},
        {"run", "--seeds", ""},
        {"run", "--seeds", "1,1"},
        {"run", "--set", "all"},
        {"run", "--profile", "large"},
        {"run", "--verbose", "1"},
    };
    for (const auto& words : wrong) {
        const Result result = command(Flaw::none, words);
        EXPECT_EQ(result.code, 2) << result.output;
        EXPECT_FALSE(result.says(" steps")) << result.output;
    }
}

TEST(Identity, NamesThisProgram) {
    const Identity identity = this_program();
    EXPECT_EQ(identity.build.size(), 40);
    EXPECT_FALSE(identity.commit.empty());
}

}  // namespace
}  // namespace nic::random
