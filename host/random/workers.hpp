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

/// Runs in the new process. What it sends arrives as `output`.
using Work = std::function<void(const std::function<void(std::string_view)>& send)>;

struct WorkResult {
    std::string output;
    /// Why the process did not come to its end: a signal, an exit code or the time limit.
    /// Empty if it did.
    std::string reason;
    double seconds = 0;
};

/// At most `processes` at one time, each for at most `limit`. The results are in the order
/// of the works.
[[nodiscard]] std::vector<WorkResult> run_workers(std::span<const Work> works,
                                                  std::size_t processes,
                                                  std::chrono::milliseconds limit);

}  // namespace nic::random
