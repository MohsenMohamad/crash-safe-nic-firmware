#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "host/checks/pass_view.hpp"
#include "interface/observation.hpp"

namespace nic::checks {

/// The bins X-02, X-04 to X-08, X-14 and from part 3 on X-09 of docs/verification/plan.md, as far
/// as they need no restart. Each name exists from the start, with count 0.
class QueueCoverage {
  public:
    using Bins = std::map<std::string, std::uint64_t>;

    explicit QueueCoverage(std::uint32_t pairs, std::uint32_t part = 2);

    void observe(const Observation& entry, const Timeline& before);
    /// Adds the counts of a run in which every check passed.
    void add(const QueueCoverage& run);

    /// `X-05 RUN, STOP` and so on.
    [[nodiscard]] const Bins& bins() const { return bins_; }
    [[nodiscard]] std::vector<std::string> empty_bins() const;

  private:
    static constexpr std::size_t kMaxQueues = 9;

    /// What has happened to a queue since its state was read last.
    struct Since {
        bool disabled = false;
        bool enabled = false;
        bool reset = false;
        bool halted = false;
    };

    void add_names(std::uint32_t pairs);
    void add_state_names();
    void add_command_names();
    void count(const std::string& bin) { ++bins_.at(bin); }
    void follow_command(const Observation& entry, const Timeline& before);
    void count_levels(const Observation& entry, const Timeline& before);
    void count_state(std::uint32_t queue, std::string_view event, const Timeline& before);
    void count_queue_command(const Observation& entry, const Timeline& before);
    void count_stuck(const Observation& entry, const Timeline& before);
    void count_frame(const Observation& entry, const Timeline& before);
    void count_drop(std::uint32_t frame, std::string_view reason, const Timeline& before);
    void count_steering(std::uint32_t frame, const Timeline& before);
    void count_coalescing(const Observation& entry, const Timeline& before);
    void count_silent_timers(const Observation& entry, const Timeline& before);

    Bins bins_;
    // Since the command in the slot arrived
    bool held_ = false;
    bool reset_ = false;
    bool stopping_ = false;
    std::array<Since, kMaxQueues> since_{};
    /// The start of the stuck operation that was counted last, with the state.
    struct Stuck {
        std::uint64_t begin_ns = 0;
        std::uint32_t state = 0;
        bool operator==(const Stuck&) const = default;
    };
    std::array<std::optional<Stuck>, kMaxQueues> stuck_{};
    std::map<std::uint32_t, std::uint32_t> generations_;  ///< By frame.
    /// The time of the timer that was counted last, although the queue was leaving.
    std::array<std::optional<std::uint64_t>, kMaxQueues> silent_ns_{};
};

}  // namespace nic::checks
