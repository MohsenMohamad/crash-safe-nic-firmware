#include "host/random/command_line.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <optional>
#include <ostream>
#include <print>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "host/checks/coverage.hpp"
#include "host/checks/judged.hpp"
#include "host/random/campaign.hpp"
#include "host/random/identity.hpp"
#include "host/random/player.hpp"
#include "host/random/replay.hpp"
#include "host/random/workers.hpp"
#include "interface/testbench.hpp"

namespace nic::random {
namespace {

constexpr std::string_view kUsage = R"(usage:
  run    [--profile small|primary|both] [--set change|qualification|stress] [--seeds N,N,...]
         [--steps N] [--jobs N] [--time-limit SECONDS] [--shrink-runs N] [--output DIRECTORY]
         [--record]
  replay FILE [--profile small|primary] [--other-program] [--time-limit SECONDS]
         [--save DIRECTORY] [--capture FILE]
)";

/// The sets of docs/verification/plan.md. The qualification set begins with the change set.
constexpr std::array<std::uint64_t, 20> kSeeds = {17,  31,  53,  71,  97,  131, 193, 257, 263, 269,
                                                  277, 281, 293, 307, 317, 331, 347, 359, 373, 389};
constexpr std::span<const std::uint64_t> kChangeSeeds = std::span{kSeeds}.first<8>();
constexpr std::uint64_t kChangeSteps = 20'000;
constexpr std::uint64_t kQualificationSteps = 200'000;
constexpr std::uint64_t kStressSeed = 401;
constexpr std::uint64_t kStressSteps = 2'000'000;
/// Runs in two processes, whose records must be equal.
constexpr std::uint64_t kSeedToRepeat = 17;

using Seconds = std::chrono::duration<double>;
/// The deadlines of docs/automation.md for a step and for a test.
constexpr Seconds kStepLimit{10};
constexpr Seconds kTestLimit{300};

/// NICT_TIME_SCALE of docs/automation.md, for slow machines.
double time_scale() {
    // NOLINTNEXTLINE(concurrency-mt-unsafe): this program has one thread
    const char* const text = std::getenv("NICT_TIME_SCALE");
    if (text == nullptr) {
        return 1;
    }
    const std::string_view word{text};
    double scale = 0;
    const auto [stop, error] = std::from_chars(word.begin(), word.end(), scale);
    if (error != std::errc{} || stop != word.end() || !(scale > 0)) {
        throw std::invalid_argument{std::format("NICT_TIME_SCALE cannot be '{}'", word)};
    }
    return scale;
}

std::chrono::milliseconds scaled(Seconds limit) {
    // So many milliseconds still fit into the argument of poll(). 0 would be no limit.
    constexpr double kLongest = 1e9;
    const double time = std::chrono::duration<double, std::milli>{limit * time_scale()}.count();
    return std::chrono::milliseconds{std::llround(std::clamp(time, 1.0, kLongest))};
}

struct Options {
    std::vector<Profile> profiles = {Profile::primary, Profile::small};
    std::vector<std::uint64_t> seeds = {kChangeSeeds.begin(), kChangeSeeds.end()};
    std::uint64_t steps = kChangeSteps;
    std::uint64_t jobs = std::max(1U, std::thread::hardware_concurrency());
    Seconds limit = kTestLimit;
    std::uint64_t shrink_runs = 2'000;
    std::filesystem::path output = "build/random-host";
    bool record = false;
    bool other_program = false;
    std::optional<std::filesystem::path> file;
    std::optional<std::filesystem::path> save;
    std::optional<std::filesystem::path> capture;
};

std::invalid_argument wrong(std::string_view option, std::string_view value) {
    return std::invalid_argument{std::format("{} cannot be '{}'", option, value)};
}

/// 0 has its place here only where it asks for a run that cannot be a PASS.
std::uint64_t to_number(std::string_view option, std::string_view text, std::uint64_t least = 0) {
    std::uint64_t value = 0;
    const auto [stop, error] = std::from_chars(text.begin(), text.end(), value);
    if (error != std::errc{} || stop != text.end() || value < least) {
        throw wrong(option, text);
    }
    return value;
}

std::vector<Profile> to_profiles(std::string_view text) {
    for (const Profile profile : {Profile::primary, Profile::small}) {
        if (text == name(profile)) {
            return {profile};
        }
    }
    if (text != "both") {
        throw wrong("--profile", text);
    }
    return Options{}.profiles;
}

std::vector<std::uint64_t> to_seeds(std::string_view text) {
    std::vector<std::uint64_t> seeds;
    for (const auto part : std::views::split(text, ',')) {
        const std::uint64_t seed = to_number("--seeds", std::string_view{part});
        // The files of a seed are in a directory of its own.
        if (std::ranges::contains(seeds, seed)) {
            throw wrong("--seeds", text);
        }
        seeds.push_back(seed);
    }
    if (seeds.empty()) {
        throw wrong("--seeds", text);
    }
    return seeds;
}

void choose_set(Options& options, std::string_view text) {
    if (text == "change") {
        options.seeds = {kChangeSeeds.begin(), kChangeSeeds.end()};
        options.steps = kChangeSteps;
    } else if (text == "qualification") {
        options.seeds = {kSeeds.begin(), kSeeds.end()};
        options.steps = kQualificationSteps;
    } else if (text == "stress") {
        options.seeds = {kStressSeed};
        options.steps = kStressSteps;
    } else {
        throw wrong("--set", text);
    }
}

/// Returns false if there is no such option with a value.
bool set_option(Options& options, std::string_view option, std::string_view value) {
    if (option == "--profile") {
        options.profiles = to_profiles(value);
    } else if (option == "--set") {
        choose_set(options, value);
    } else if (option == "--seeds") {
        options.seeds = to_seeds(value);
    } else if (option == "--steps") {
        options.steps = to_number(option, value);
    } else if (option == "--jobs") {
        options.jobs = to_number(option, value, 1);
    } else if (option == "--time-limit") {
        options.limit = std::chrono::seconds{to_number(option, value, 1)};
    } else if (option == "--shrink-runs") {
        options.shrink_runs = to_number(option, value);
    } else if (option == "--output") {
        options.output = value;
    } else if (option == "--save") {
        options.save = value;
    } else if (option == "--capture") {
        options.capture = value;
    } else {
        return false;
    }
    return true;
}

Options parse(std::span<const std::string_view> arguments) {
    Options options;
    while (!arguments.empty()) {
        const std::string_view option = arguments.front();
        arguments = arguments.subspan(1);
        if (option == "--record") {
            options.record = true;
        } else if (option == "--other-program") {
            options.other_program = true;
        } else if (!option.starts_with("--") && !options.file) {
            options.file = option;
        } else if (!arguments.empty() && set_option(options, option, arguments.front())) {
            arguments = arguments.subspan(1);
        } else {
            throw std::invalid_argument{std::format("'{}' is no option or has no value", option)};
        }
    }
    return options;
}

std::string_view result_name(State state) {
    constexpr std::array<std::string_view, 3> kNames = {"PASS", "FAIL", "ERROR"};
    return kNames.at(static_cast<std::size_t>(std::to_underlying(state)));
}

/// Whether the card may have ended the process. An exception of the test bench and the
/// limit of a test give no verdict. For everything else nobody can tell who is to blame,
/// and then it is the card, so that no crash of the firmware passes for a mistake here.
bool is_crash(const WorkResult& result) {
    return result.end == End::crash || result.end == End::done;
}

/// What the process of a seed has reported, or why it has not.
SeedReport judge(const WorkResult& result) {
    std::optional<SeedReport> report = parse_report(result.output);
    if (result.end == End::done && report) {
        return *std::move(report);
    }
    const std::string reason =
        result.end == End::done ? std::string{"crash: ended without a report"} : result.reason;
    if (report && report->state == State::fail) {
        // The verdict was there already.
        report->reason += std::format(" | not shrunk to the end: {}", reason);
        return *std::move(report);
    }
    SeedReport lost;
    lost.state = is_crash(result) ? State::fail : State::error;
    lost.reason = reason;
    return lost;
}

std::string read(const std::filesystem::path& path) {
    std::ifstream stream{path, std::ios::binary};
    std::string text{std::istreambuf_iterator<char>{stream}, {}};
    if (!stream) {
        throw std::runtime_error{std::format("cannot read {}", path.string())};
    }
    return text;
}

/// Makes a replay file of what a process has left that did not come to its end.
void save_unfinished(const std::filesystem::path& directory, Ending ending) {
    const std::filesystem::path running = directory / kRunningFile;
    if (!std::filesystem::exists(running)) {
        return;
    }
    if (const auto text = close_unfinished(read(running), ending)) {
        if (!std::filesystem::exists(directory / kReplayFile)) {
            std::ofstream{directory / kReplayFile, std::ios::binary} << *text;
        }
    }
    std::filesystem::remove(running);
}

/// A command that only this program gives itself: one seed, whose directory is the output.
/// It writes the report for `judge` in the place of a result.
constexpr std::string_view kSeedCommand = "seed";

std::vector<std::string> seed_command(const Program& program, Profile profile, const SeedRun& run) {
    std::vector<std::string> words = program.start;
    words.insert(
        words.end(),
        {std::string{kSeedCommand}, "--profile", std::string{name(profile)}, "--seeds",
         std::to_string(run.seed), "--steps", std::to_string(run.steps), "--shrink-runs",
         std::to_string(run.shrink_runs), "--output", run.directory.value_or("").string()});
    if (run.record) {
        words.emplace_back("--record");
    }
    return words;
}

int run_one(const Options& options, const Program& program, std::ostream& out) {
    try {
        const Card card{.profile = options.profiles.front(),
                        .make = program.make,
                        .step_limit = scaled(kStepLimit),
                        .scope = program.scope,
                        .card_part = program.card_part};
        run_seed(card,
                 {.seed = options.seeds.front(),
                  .steps = options.steps,
                  .identity = this_program(),
                  .directory = options.output,
                  .record = options.record,
                  .shrink_runs = options.shrink_runs},
                 [&](const SeedReport& report) { out << to_text(report) << std::flush; });
    } catch (const std::exception& error) {
        std::println(stderr, "{}", error.what());
        return kExceptionCode;
    }
    return 0;
}

/// All seeds of one command.
class Campaign {
  public:
    Campaign(Options options, Program program, std::ostream& out)
        : options_{std::move(options)},
          program_{std::move(program)},
          out_{&out},
          totals_{Total{Profile::primary, program_.scope}, Total{Profile::small, program_.scope}} {}

    State run() {
        for (const Profile profile : options_.profiles) {
            for (const std::uint64_t seed : options_.seeds) {
                add(profile, seed, false);
                if (seed == kSeedToRepeat) {
                    add(profile, seed, true);
                }
            }
        }
        const std::vector<WorkResult> results =
            run_workers(works_, options_.jobs, scaled(options_.limit));
        for (std::size_t i = 0; i < jobs_.size(); ++i) {
            finish(jobs_[i], results[i]);
        }
        for (const Profile profile : options_.profiles) {
            print_total(profile);
        }
        if (!first_.empty()) {
            std::println(*out_, "first failure: {}", first_);
        }
        // An ERROR elsewhere does not take back a failure.
        return failed_ ? State::fail : worst_;
    }

  private:
    struct Job {
        Profile profile = Profile::primary;
        SeedRun run;
        std::filesystem::path directory;
        bool again = false;
    };

    void add(Profile profile, std::uint64_t seed, bool again) {
        const std::filesystem::path directory =
            options_.output / std::format("{}-{}{}", name(profile), seed, again ? "-again" : "");
        const Job job{.profile = profile,
                      .run = {.seed = seed,
                              .steps = options_.steps,
                              .identity = this_program(),
                              .directory = directory,
                              .record = options_.record,
                              .shrink_runs = again ? 0 : options_.shrink_runs},
                      .directory = directory,
                      .again = again};
        jobs_.push_back(job);
        if (again) {
            // Not as a child like the others, because all of them have the address layout of
            // this program. A result that depends on it must not come out equal.
            works_.push_back(program(seed_command(program_, profile, job.run)));
            return;
        }
        const Card card{.profile = profile,
                        .make = program_.make,
                        .step_limit = scaled(kStepLimit),
                        .scope = program_.scope,
                        .card_part = program_.card_part};
        works_.emplace_back([job, card](const auto& send) {
            run_seed(card, job.run, [&](const SeedReport& report) { send(to_text(report)); });
        });
    }

    void finish(const Job& job, const WorkResult& result) {
        save_unfinished(job.directory, is_crash(result) ? Ending::crash : Ending::error);
        SeedReport report = judge(result);
        if (job.again) {
            compare(report);
        } else {
            total(job.profile).add(report);
        }
        const std::string line =
            std::format("{} seed {} {}{}: {} steps, {} episodes, hash {:#018x}, {:.2f} s{}{}",
                        result_name(report.state), job.run.seed, name(job.profile),
                        job.again ? " again" : "", report.steps, report.episodes, report.hash,
                        result.seconds, report.traits.empty() ? "" : ", ", report.traits);
        std::println(*out_, "{}", line);
        if (report.state != State::pass) {
            const std::string text =
                std::format("{}\n  files: {}", report.reason, job.directory.string());
            std::println(*out_, "  {}", text);
            if (first_.empty()) {
                first_ = std::format("seed {} {}: {}", job.run.seed, name(job.profile), text);
            }
        }
        worst_ = std::max(worst_, report.state);
        failed_ = failed_ || report.state == State::fail;
        previous_ = std::move(report);
    }

    /// With the run just before, of the same seed.
    void compare(SeedReport& report) const {
        if (report.state == State::pass && previous_.state == State::pass &&
            report.hash != previous_.hash) {
            report.state = State::error;
            report.reason = "the same seed gave another record in another process";
        }
    }

    Total& total(Profile profile) { return totals_.at(profile == Profile::small ? 1 : 0); }

    void print_total(Profile profile) {
        const Total& total = this->total(profile);
        std::println(*out_, "{}: {} steps", name(profile), total.steps());
        for (const Counts* counts : {&total.activity(), &total.bins()}) {
            for (const auto& [name, count] : *counts) {
                std::println(*out_, "  {:>9} {}", count, name);
            }
        }
        const std::vector<std::string> missing = total.missing();
        for (const std::string& line : missing) {
            std::println(*out_, "  missing {}", line);
        }
        // A seed ends with its first failure, so little coverage says nothing more then.
        if (!missing.empty() && !failed_) {
            worst_ = State::error;
            if (first_.empty()) {
                first_ = std::format("{}: too little coverage", name(profile));
            }
        }
    }

    Options options_;
    Program program_;
    std::ostream* out_;
    std::vector<Job> jobs_;
    std::vector<Work> works_;
    std::array<Total, 2> totals_;
    SeedReport previous_;
    State worst_ = State::pass;
    bool failed_ = false;
    std::string first_;
};

State error(std::ostream& out, std::string_view reason) {
    std::println(out, "{}", reason);
    return State::error;
}

State run_file(const Options& options, const Program& program, std::ostream& out) {
    if (!options.file) {
        return error(out, "replay needs a file");
    }
    const std::expected<Replay, std::string> replay = parse_replay(read(*options.file));
    if (!replay) {
        return error(out, replay.error());
    }
    if (!std::ranges::contains(options.profiles, replay->profile)) {
        return error(out, std::format("the file is for the profile {}", name(replay->profile)));
    }
    if (replay->scope > program.scope) {
        return error(out, std::format("the file needs a card with part {} of stage 3",
                                      part_of(replay->scope)));
    }
    if (options.capture && !program.make_capture) {
        return error(out, "this card cannot write a packet capture yet");
    }
    const std::optional<std::string> other = foreign(replay->identity, this_program());
    if (other && !options.other_program) {
        return error(out, *other + ". --other-program runs it without comparing the record");
    }
    const Card card{.profile = replay->profile,
                    .make = program.make,
                    .step_limit = scaled(kStepLimit),
                    .save = options.save,
                    .capture = options.capture,
                    .make_capture = program.make_capture,
                    .scope = program.scope,
                    .card_part = program.card_part};
    const std::array<Work, 1> work = {
        [&](const auto& send) { send(to_text(rerun(card, *replay, !other))); }};
    const std::vector<WorkResult> results = run_workers(work, 1, scaled(options.limit));
    const SeedReport report = judge(results.front());
    std::println(out, "{} episodes, {} steps, hash {:#018x}, {:.2f} s", report.episodes,
                 report.steps, report.hash, results.front().seconds);
    if (!report.reason.empty()) {
        std::println(out, "{}", report.reason);
    }
    return report.state;
}

State run(std::span<const std::string_view> arguments, const Program& program, std::ostream& out) {
    const std::string_view command = arguments.empty() ? std::string_view{} : arguments.front();
    if (command != "run" && command != "replay") {
        return error(out, kUsage);
    }
    const Options options = parse(arguments.subspan(1));
    if (command == "replay") {
        return run_file(options, program, out);
    }
    if (options.file) {
        return error(out, std::format("run takes no file, but got '{}'", options.file->string()));
    }
    const Identity identity = this_program();
    std::println(out, "commit {}, build {}", identity.commit, identity.build);
    return Campaign{options, program, out}.run();
}

}  // namespace

int run_command_line(std::span<const std::string_view> arguments, const Program& program,
                     std::ostream& out) {
    State state = State::error;
    try {
        if (!arguments.empty() && arguments.front() == kSeedCommand) {
            return run_one(parse(arguments.subspan(1)), program, out);
        }
        state = run(arguments, program, out);
    } catch (const std::exception& error) {
        std::println(out, "{}", error.what());
    }
    std::println(out, "result: {}", result_name(state));
    return std::to_underlying(state);
}

int run_command_line(std::span<char* const> words, const Program& program) noexcept {
    try {
        const std::vector<std::string_view> arguments{words.begin(), words.end()};
        return run_command_line(arguments, program, std::cout);
    } catch (const std::exception& error) {
        std::cerr << error.what() << "\nresult: ERROR\n";
        return std::to_underlying(State::error);
    }
}

}  // namespace nic::random
