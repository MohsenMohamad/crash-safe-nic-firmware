#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

/// Runs work in processes of its own. The firmware has one state structure, so two cards
/// need two processes, and a crash or an endless loop ends only one of them.
namespace nic::random {

/// How a process came to its end.
enum class End : std::uint8_t {
    done,        ///< The work returned.
    exception,   ///< The work threw one.
    crash,       ///< A signal or a foreign exit code. SIGALRM is the limit of a step.
    time_limit,  ///< Stopped, because the whole work took too long.
};

/// Runs in the new process. What it sends arrives as `output`.
using Work = std::function<void(const std::function<void(std::string_view)>& send)>;

struct WorkResult {
    std::string output;
    End end = End::done;
    std::string reason;  ///< In words. Empty with End::done.
    double seconds = 0;
};

/// At most `processes` at one time, each for at most `limit`. The results are in the order
/// of the works.
[[nodiscard]] std::vector<WorkResult> run_workers(std::span<const Work> works,
                                                  std::size_t processes,
                                                  std::chrono::milliseconds limit);

}  // namespace nic::random
