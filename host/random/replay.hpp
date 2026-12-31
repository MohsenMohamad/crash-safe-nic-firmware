#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "host/random/operation.hpp"
#include "host/random/player.hpp"
#include "interface/testbench.hpp"

/// The replay file: one JSON object per line, as host/random/README.md describes it. A
/// file comes from outside, so every line is checked before anything runs.
namespace nic::random {

/// Of a card without queues, as in stage 2.
inline constexpr std::uint32_t kReplayVersion = 1;
/// Of a card with queues. It has rings and their operations, and no slot for commands.
inline constexpr std::uint32_t kQueueVersion = 2;
/// Of a card with coalescing. It has one operation more.
inline constexpr std::uint32_t kCoalescingVersion = 3;
[[nodiscard]] constexpr std::uint32_t version_of(Scope scope) {
    return kReplayVersion + std::to_underlying(scope);
}

/// The program that wrote a file.
struct Identity {
    std::string commit;  ///< Ends in `+` if the source had local changes, or is `unknown`.
    std::string build;   ///< The build ID of the program.
    bool operator==(const Identity&) const = default;
};

/// How a recorded run ended. After `error` there is no verdict, and after `crash` the
/// program crashed in the last operation of the file, or a deadline ended it there.
enum class Ending : std::uint8_t { pass, fail, error, crash };

struct RecordedEpisode {
    Episode episode;
    std::uint64_t steps = 0;
    std::uint64_t hash = 0;  ///< The final state hash. 0 after a crash.
    bool operator==(const RecordedEpisode&) const = default;
};

struct Replay {
    Identity identity;
    Profile profile = Profile::primary;
    std::uint64_t seed = 0;
    Scope scope = Scope::settings;  ///< The version of the file says it.
    std::vector<RecordedEpisode> episodes;
    Ending ending = Ending::pass;
    Failure failure;  ///< With Ending::fail.
    bool operator==(const Replay&) const = default;
};

// The lines of a file, each with its end. A run writes them one by one, so that a crash
// leaves everything up to the operation that caused it.
[[nodiscard]] std::string header_line(const Identity& identity, Profile profile, std::uint64_t seed,
                                      Scope scope = Scope::settings);
[[nodiscard]] std::string episode_line(const Beginning& beginning);
[[nodiscard]] std::string operation_line(const Operation& operation);
[[nodiscard]] std::string episode_end_line(std::uint64_t steps, std::uint64_t hash);
/// The last line. `text` is everything before it.
[[nodiscard]] std::string ending_line(std::string_view text, Ending ending, const Failure& failure);

[[nodiscard]] std::string to_text(const Replay& replay);

/// The file, or one line about the first thing that is wrong with it.
[[nodiscard]] std::expected<Replay, std::string> parse_replay(std::string_view text);

/// Makes a whole file of what a process has left that ended early: its last episode and
/// this ending, `crash` or `error`. Nothing if no episode has begun.
[[nodiscard]] std::optional<std::string> close_unfinished(std::string_view text, Ending ending);

/// Why this program cannot promise the recorded result, if it cannot. The same source
/// gives the same run with every compiler.
[[nodiscard]] std::optional<std::string> foreign(const Identity& file, const Identity& program);

}  // namespace nic::random
