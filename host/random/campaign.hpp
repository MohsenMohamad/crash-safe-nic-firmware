#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "host/random/player.hpp"
#include "host/random/replay.hpp"
#include "interface/testbench.hpp"

/// A seed from its first to its last episode, and the verdict on several seeds.
namespace nic::random {

struct SeedReport {
    State state = State::error;
    std::string reason;  ///< Empty with State::pass.
    std::string traits;
    std::uint64_t steps = 0;
    std::uint64_t episodes = 0;
    std::uint64_t hash = 0;  ///< Of the final state hashes of all episodes.
    Counts bins;
    Counts activity;
    std::set<std::string> judged;  ///< The checks that judged something.
    bool operator==(const SeedReport&) const = default;
};
[[nodiscard]] std::string to_text(const SeedReport& report);
/// The last complete report in this text.
[[nodiscard]] std::optional<SeedReport> parse_report(std::string_view text);

struct SeedRun {
    std::uint64_t seed = 0;
    std::uint64_t steps = 0;
    Identity identity;
    /// For the replay files. Without it none is written.
    std::optional<std::filesystem::path> directory;
    bool record = false;            ///< Also writes a replay file of the whole seed.
    std::uint64_t shrink_runs = 0;  ///< At most so many episodes to shrink a failure.
};

// The files in the directory of a seed.
inline constexpr std::string_view kRunningFile = "running.jsonl";  ///< Only until the end.
inline constexpr std::string_view kReplayFile = "replay.jsonl";    ///< The failing episode.
inline constexpr std::string_view kShrunkFile = "shrunk.jsonl";
inline constexpr std::string_view kRecordFile = "record.jsonl";

/// Runs until all steps are done or something is wrong. `send` gets the report. After a
/// failure it gets it before the shrinking, which may take long, and once more behind it.
void run_seed(const Card& card, const SeedRun& run,
              const std::function<void(const SeedReport&)>& send);

/// Runs a replay file again. On the `same_program` that wrote it, everything must come out
/// as recorded, and anything else is State::error.
[[nodiscard]] SeedReport rerun(const Card& card, const Replay& replay, bool same_program);

/// What several seeds of one profile have reached together.
class Total {
  public:
    explicit Total(Profile profile = Profile::primary, Scope scope = Scope::settings)
        : profile_{profile}, scope_{scope} {}

    void add(const SeedReport& report);
    [[nodiscard]] std::uint64_t steps() const { return steps_; }
    [[nodiscard]] const Counts& bins() const { return bins_; }
    [[nodiscard]] const Counts& activity() const { return activity_; }
    /// What docs/verification/plan.md asks for and is not there: a step, 10 hits in each
    /// bin, the minimum activity, and a sample for each check. One line for each. On a card
    /// with queues a smaller set than the one for qualification needs its share of the
    /// activity, and no hits in the bins of the queues.
    [[nodiscard]] std::vector<std::string> missing() const;

  private:
    Profile profile_;
    Scope scope_;
    std::uint64_t steps_ = 0;
    Counts bins_;
    Counts activity_;
    std::set<std::string> judged_;
};
/// The smallest number of this activity that the qualification set needs.
[[nodiscard]] std::uint64_t minimum_of(std::string_view activity);
/// The steps of one profile in the qualification set.
inline constexpr std::uint64_t kQualificationSteps = 20ULL * 200'000;
/// Whether a correct firmware can come to this bin of the queues. The others of
/// docs/verification/plan.md need its tests with a wrong one.
[[nodiscard]] bool is_reachable(std::string_view bin);

}  // namespace nic::random
