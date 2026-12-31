#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "host/checks/check.hpp"
#include "host/checks/coverage.hpp"
#include "host/checks/judged.hpp"
#include "host/random/operation.hpp"
#include "host/random/wire_tap.hpp"
#include "host/reference/ring.hpp"
#include "interface/testbench.hpp"

namespace nic::random {

/// The card that a run drives.
struct Card {
    Profile profile = Profile::primary;
    /// `nic::make_machine`, or a stand-in.
    checks::JudgedMachine::Make make;
    /// How long the card may take for one step. After that, SIGALRM ends the process.
    /// Without a limit, 0, nothing ends an endless loop.
    std::chrono::milliseconds step_limit{0};
    /// Where each episode leaves its record, in the place of the one before.
    std::optional<std::filesystem::path> save = std::nullopt;
    /// The same for the frames at its cable, if there is something that writes them.
    std::optional<std::filesystem::path> capture = std::nullopt;
    MakeCapture make_capture = nullptr;
    /// What firmware and device model both have.
    Scope scope = Scope::settings;
    /// The part of stage 3 that the device model alone has, 0 for the same as the card.
    std::uint32_t card_part = 0;
};

/// Every check that judges a card without queues, and behind them those of the queues.
inline constexpr std::array<checks::CheckId, 19> kChecks = {
    checks::CheckId::harness, checks::CheckId::registers,   checks::CheckId::loop,
    checks::CheckId::time,    checks::CheckId::trace,       checks::CheckId::host,
    checks::CheckId::restart, checks::CheckId::acknowledge, checks::CheckId::bank,
    checks::CheckId::window,  checks::CheckId::classifier,  checks::CheckId::ring,
    checks::CheckId::chain,   checks::CheckId::dma,         checks::CheckId::count,
    checks::CheckId::notify,  checks::CheckId::queue,       checks::CheckId::rate,
    checks::CheckId::drain};
[[nodiscard]] constexpr std::span<const checks::CheckId> checks_of(Scope scope) {
    return std::span{kChecks}.first(scope >= Scope::queues ? kChecks.size() : checks::kCheckCount);
}

/// The counts of host/checks and of this library by name. A seed runs in a process of its
/// own, so they reach the program that adds them up as text.
using Counts = std::map<std::string, std::uint64_t>;

/// The activity that docs/verification/plan.md asks for besides from part 2 on.
inline constexpr std::string_view kResets = "resets";
inline constexpr std::string_view kForcedStops = "forced stops";
/// From part 3 on.
inline constexpr std::string_view kHaltedNotifications = "notifications at HALTED";
inline constexpr std::array<std::pair<std::string_view, reference::Counter>, 5> kQueueDrops = {
    {{"drops with QUEUE", reference::Counter::rx_queue},
     {"drops with NO_BUFFER", reference::Counter::rx_no_buffer},
     {"drops with BUFFER_SIZE", reference::Counter::rx_buffer_size},
     {"drops with DISCARD", reference::Counter::rx_discard},
     {"drops with RING_ERROR", reference::Counter::rx_ring_error}}};

/// PASS, FAIL and ERROR of docs/automation.md.
enum class State : std::uint8_t { pass, fail, error };

/// What a check found first.
struct Failure {
    std::string check;
    std::string rule;
    std::string field;
    bool operator==(const Failure&) const = default;
};

/// The failure without what changes from run to run: the numbers of frames, runs and
/// records, and hashes. The addresses of registers stay. Two failures are the same one if
/// these are equal.
[[nodiscard]] Failure signature(const Failure& failure);

/// One episode after its end.
struct Played {
    State state = State::error;
    /// One line about the first failure, or about the reason for no verdict.
    std::string reason;
    Failure failure;  ///< With State::fail.
    std::uint64_t steps = 0;
    /// Of every entry of the record and the active settings at the end.
    std::uint64_t hash = 0;
    checks::Coverage coverage;
    /// With queues: the bins that touch them, resets, forced stops, the drops that need a
    /// queue, and with coalescing the notifications at HALTED. Empty if a check failed.
    Counts queue_bins;
    Counts queue_activity;
    /// The checks that judged something.
    std::set<checks::CheckId> sampled;
};

/// The next operation for this state, or none at the end of the episode.
using Source = std::function<std::optional<Operation>(const checks::Suite&)>;
/// Sees each operation before it acts, so that it is known even if the program ends there.
using Listener = std::function<void(const Operation&)>;

/// Runs one episode from the power-on to the shutdown of docs/verification/plan.md, or to
/// the first failure. An episode with rings needs a card with queues. An exception from the card,
/// or from what looks at it, ends the process like any other crash.
[[nodiscard]] Played play(const Card& card, const Beginning& beginning, const Source& source,
                          const Listener& listener = {});
/// Runs the operations of an episode that is there already.
[[nodiscard]] Played play(const Card& card, const Episode& episode);

}  // namespace nic::random
