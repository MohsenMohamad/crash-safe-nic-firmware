#include "host/random/campaign.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "host/checks/check.hpp"
#include "host/checks/coverage.hpp"
#include "host/checks/queue_coverage.hpp"
#include "host/checks/spec.hpp"
#include "host/checks/suite.hpp"
#include "host/random/generator.hpp"
#include "host/random/hash.hpp"
#include "host/random/operation.hpp"
#include "host/random/player.hpp"
#include "host/random/replay.hpp"
#include "host/random/shrink.hpp"

namespace nic::random {
namespace {

constexpr std::string_view kLastLine = "report complete";
constexpr std::uint64_t kHitsOfEachBin = 10;

std::uint64_t to_number(std::string_view text) {
    std::uint64_t value = 0;
    std::from_chars(text.begin(), text.end(), value);
    return value;
}

/// Writes at once, so that everything is there after a crash.
class File {
  public:
    explicit File(const std::filesystem::path& path) : stream_{path, std::ios::binary} { put(""); }
    void put(std::string_view text) {
        stream_ << text << std::flush;
        if (!stream_) {
            throw std::runtime_error{"cannot write a replay file"};
        }
    }

  private:
    std::ofstream stream_;
};

/// The files of one seed. Every function does nothing without a directory.
class Files {
  public:
    Files(const SeedRun& run, const Card& card)
        : directory_{run.directory},
          header_{header_line(run.identity, card.profile, run.seed, card.scope)},
          recorded_{header_} {
        if (!directory_) {
            return;
        }
        std::filesystem::create_directories(*directory_);
        for (const std::string_view old : {kReplayFile, kShrunkFile, kRecordFile}) {
            std::filesystem::remove(*directory_ / old);
        }
        if (run.record) {
            record_.emplace(*directory_ / kRecordFile);
            record_->put(header_);
        }
    }

    void begin(const Beginning& beginning) {
        if (directory_) {
            running_.emplace(*directory_ / kRunningFile);
            running_->put(header_);
        }
        put(episode_line(beginning));
    }
    void put(const std::string& line) {
        if (running_) {
            running_->put(line);
        }
        if (record_) {
            record_->put(line);
            recorded_ += line;
        }
    }
    void save(std::string_view name, const Replay& replay) const {
        if (directory_) {
            File{*directory_ / name}.put(to_text(replay));
        }
    }
    void end(Ending ending, const Failure& failure) {
        if (record_) {
            record_->put(ending_line(recorded_, ending, failure));
        }
        if (directory_) {
            running_.reset();
            std::filesystem::remove(*directory_ / kRunningFile);
        }
    }

  private:
    std::optional<std::filesystem::path> directory_;
    std::string header_;
    std::optional<File> running_;
    std::optional<File> record_;
    std::string recorded_;  ///< For the checksum.
};

Ending ending_of(State state) {
    switch (state) {
        case State::pass:
            return Ending::pass;
        case State::fail:
            return Ending::fail;
        case State::error:
            break;
    }
    return Ending::error;
}

void add(Counts& sum, const Counts& counts) {
    for (const auto& [name, count] : counts) {
        sum[name] += count;
    }
}

void add_episode(SeedReport& report, const Played& played) {
    report.state = played.state;
    report.reason = played.reason;
    report.steps += played.steps;
    ++report.episodes;
    for (const checks::CheckId check : played.sampled) {
        report.judged.emplace(name(check));
    }
}

/// Of a minimum for the whole qualification set, and never nothing.
std::uint64_t share_of(std::uint64_t least, std::uint64_t steps) {
    if (least == 0 || steps >= kQualificationSteps) {
        return least;
    }
    return std::max<std::uint64_t>(least * steps / kQualificationSteps, 1);
}

}  // namespace

std::string to_text(const SeedReport& report) {
    std::string text =
        std::format("state {}\nreason {}\ntraits {}\nsteps {}\nepisodes {}\nhash {}\n",
                    std::to_underlying(report.state), report.reason, report.traits, report.steps,
                    report.episodes, report.hash);
    for (const auto& [name, count] : report.bins) {
        text += std::format("bin {} {}\n", count, name);
    }
    for (const auto& [name, count] : report.activity) {
        text += std::format("activity {} {}\n", count, name);
    }
    for (const std::string& check : report.judged) {
        text += std::format("judged {}\n", check);
    }
    return text + std::format("{}\n", kLastLine);
}

std::optional<SeedReport> parse_report(std::string_view text) {
    std::optional<SeedReport> complete;
    SeedReport report;
    for (const auto part : std::views::split(text, '\n')) {
        const std::string_view line{part};
        const std::size_t space = line.find(' ');
        const std::string_view key = line.substr(0, space);
        const std::string_view value =
            space == std::string_view::npos ? std::string_view{} : line.substr(space + 1);
        // `count name`
        const auto counted = [&](Counts& counts) {
            counts[std::string{value.substr(value.find(' ') + 1)}] = to_number(value);
        };
        if (line == kLastLine) {
            complete = std::exchange(report, {});
        } else if (key == "state") {
            report.state = static_cast<State>(to_number(value));
        } else if (key == "reason") {
            report.reason = value;
        } else if (key == "traits") {
            report.traits = value;
        } else if (key == "steps") {
            report.steps = to_number(value);
        } else if (key == "episodes") {
            report.episodes = to_number(value);
        } else if (key == "hash") {
            report.hash = to_number(value);
        } else if (key == "bin") {
            counted(report.bins);
        } else if (key == "activity") {
            counted(report.activity);
        } else if (key == "judged") {
            report.judged.emplace(value);
        }
    }
    return complete;
}

void run_seed(const Card& card, const SeedRun& run,
              const std::function<void(const SeedReport&)>& send) {
    Generator generator{run.seed, card.profile, card.scope};
    Files files{run, card};
    SeedReport report;
    report.reason = "no step was executed";
    report.traits = to_string(generator.traits());
    checks::Coverage coverage;
    Counts queue_bins;
    Counts queue_activity;
    Hash hash;
    RecordedEpisode last;
    Played played;
    while (report.steps < run.steps) {
        last = {.episode = {.beginning = generator.begin(), .operations = {}}};
        files.begin(last.episode.beginning);
        const std::uint64_t length = std::min(generator.length(), run.steps - report.steps);
        played = play(
            card, last.episode.beginning,
            [&](const checks::Suite& state) {
                return last.episode.operations.size() == length
                           ? std::nullopt
                           : std::optional{generator.next(state)};
            },
            [&](const Operation& operation) {
                last.episode.operations.push_back(operation);
                files.put(operation_line(operation));
            });
        files.put(episode_end_line(played.steps, played.hash));
        hash.add(played.hash);
        add_episode(report, played);
        if (played.state != State::pass) {
            break;
        }
        coverage.add(played.coverage);
        add(queue_bins, played.queue_bins);
        add(queue_activity, played.queue_activity);
    }
    report.hash = hash.value();
    report.bins = coverage.bins();
    report.activity = coverage.activity();
    add(report.bins, queue_bins);
    add(report.activity, queue_activity);
    if (report.state != State::pass && report.episodes != 0) {
        last.steps = played.steps;
        last.hash = played.hash;
        Replay replay{.identity = run.identity,
                      .profile = card.profile,
                      .seed = run.seed,
                      .scope = card.scope,
                      .episodes = {last},
                      .ending = ending_of(played.state),
                      .failure = played.failure};
        files.save(kReplayFile, replay);
        if (played.state == State::fail && run.shrink_runs != 0) {
            send(report);
            const Shrunk shrunk = shrink(card, last.episode, played, run.shrink_runs);
            replay.episodes = {{.episode = shrunk.episode,
                                .steps = shrunk.played.steps,
                                .hash = shrunk.played.hash}};
            replay.failure = shrunk.played.failure;
            files.save(kShrunkFile, replay);
            report.reason += std::format(" | shrunk from {} to {} steps in {} runs", last.steps,
                                         shrunk.played.steps, shrunk.runs);
        }
    }
    files.end(ending_of(report.state), played.failure);
    send(report);
}

SeedReport rerun(const Card& card, const Replay& replay, bool same_program) {
    SeedReport report;
    report.reason = "no step was executed";
    Hash hash;
    Played played;
    bool equal = true;
    for (const RecordedEpisode& recorded : replay.episodes) {
        played = play(card, recorded.episode);
        hash.add(played.hash);
        add_episode(report, played);
        equal = equal && played.hash == recorded.hash && played.steps == recorded.steps;
        if (played.state != State::pass) {
            break;
        }
    }
    report.hash = hash.value();
    if (report.state == State::error) {
        return report;
    }
    if (report.state == State::fail) {
        const bool same =
            replay.ending == Ending::fail && signature(played.failure) == signature(replay.failure);
        report.reason += same ? " | the recorded failure" : " | not the recorded result";
    }
    if (same_program && (ending_of(report.state) != replay.ending || !equal)) {
        report.state = State::error;
        report.reason += " | the same program gave another record";
    }
    return report;
}

void Total::add(const SeedReport& report) {
    steps_ += report.steps;
    random::add(bins_, report.bins);
    random::add(activity_, report.activity);
    judged_.insert(report.judged.begin(), report.judged.end());
}

std::uint64_t minimum_of(std::string_view activity) {
    constexpr std::uint64_t kCommands = 1'000;
    constexpr std::uint64_t kDropsOfEachReason = 10'000;
    constexpr std::uint64_t kResetsAndForcedStops = 200;
    constexpr std::uint64_t kAtHalted = 100;
    if (activity.starts_with("drops")) {
        return kDropsOfEachReason;
    }
    if (activity == kResets || activity == kForcedStops) {
        return kResetsAndForcedStops;
    }
    if (activity == kHaltedNotifications) {
        return kAtHalted;
    }
    return activity.ends_with("commands") ? kCommands : 0;
}

bool is_reachable(std::string_view bin) {
    // The commands of the reconciler, and those that the races R11 and R13 make illegal.
    constexpr std::array<std::string_view, 11> kCommands = {
        "DISABLED, START", "RUN, STOP",     "RUN, ABORT",    "STOPPING, ABORT",
        "ABORTING, FORCE", "HALTED, ABORT", "HALTED, FORCE", "HALTED, RELEASE",
        "HALTED, RESUME",  "ERROR, STOP",   "ERROR, ABORT"};
    constexpr std::string_view kStateAndCommand = "X-05 ";
    return !bin.starts_with(kStateAndCommand) || !bin.contains(',') ||
           std::ranges::contains(kCommands, bin.substr(kStateAndCommand.size()));
}

std::vector<std::string> Total::missing() const {
    std::vector<std::string> lines;
    if (steps_ == 0) {
        lines.emplace_back("no step was executed");
    }
    // Every name exists there from the start, also if no seed has reported it.
    const checks::Coverage names;
    const auto require = [&](const Counts& counts, const std::string& name, std::uint64_t least) {
        const auto found = counts.find(name);
        const std::uint64_t count = found == counts.end() ? 0 : found->second;
        if (count < least) {
            lines.push_back(std::format("{}: {} of {}", name, count, least));
        }
    };
    const bool whole = steps_ >= kQualificationSteps;
    // A smaller set with queues needs its share.
    const std::uint64_t steps = scope_ >= Scope::queues ? steps_ : kQualificationSteps;
    const auto share = [&](std::uint64_t least) { return share_of(least, steps); };
    for (const auto& [name, count] : names.bins()) {
        require(bins_, name, kHitsOfEachBin);
    }
    for (const auto& [name, count] : names.activity()) {
        require(activity_, name, share(minimum_of(name)));
    }
    if (scope_ >= Scope::queues) {
        const checks::QueueCoverage more{checks::spec::numbers(profile_).pairs, part_of(scope_)};
        for (const auto& [name, count] : more.bins()) {
            require(bins_, name, whole && is_reachable(name) ? kHitsOfEachBin : 0);
        }
        std::vector<std::string_view> activities = {kResets, kForcedStops};
        if (scope_ >= Scope::coalescing) {
            activities.push_back(kHaltedNotifications);
        }
        for (const std::string_view name : activities) {
            require(activity_, std::string{name}, share(minimum_of(name)));
        }
        for (const auto& [name, counter] : kQueueDrops) {
            require(activity_, std::string{name}, share(minimum_of(name)));
        }
    }
    for (const checks::CheckId check : checks_of(scope_)) {
        if (!judged_.contains(std::string{name(check)})) {
            lines.push_back(std::format("{} never had anything to judge", name(check)));
        }
    }
    return lines;
}

}  // namespace nic::random
