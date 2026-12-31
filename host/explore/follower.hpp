#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

#include "host/checks/spec.hpp"
#include "interface/observation.hpp"

namespace nic::explore {

/// What the record tells about the chains and that no register shows. A value, like the
/// invariants.
class Follower {
  public:
    static constexpr std::size_t kSteps = 4;
    enum class Progress : std::uint8_t {
        none,
        begun,
        stuck,  ///< Begun more than 20 ms ago.
        over
    };
    static bool is_under_way(Progress step) {
        return step == Progress::begun || step == Progress::stuck;
    }
    struct Chain {
        std::uint64_t number = 0;
        std::array<Progress, kSteps> steps{};
        /// The generation of the settings that its frame holds.
        std::optional<std::uint32_t> generation;
    };
    struct Queue {
        std::uint32_t state = checks::spec::kDisabled;
        std::vector<Chain> chains;  ///< In flight, in the order of their fetch.
        std::vector<Chain> fenced;  ///< Given up by FORCE, with operations under way.
        std::uint32_t unreported = 0;

        /// In RUN, and as far as INV-3 is concerned in ERROR: nobody wants the queue to stop.
        [[nodiscard]] bool fetches() const {
            return state == checks::spec::kRun || state == checks::spec::kError;
        }
    };

    explicit Follower(std::uint32_t queues) : queues_(queues) {}

    void observe(const Observation& entry);
    /// Q_STATE, which has no entry behind a command of the firmware.
    void show_state(std::uint32_t queue, std::uint32_t state);

    /// Every operation that is under way has become old.
    void grow_old();

    [[nodiscard]] const std::vector<Queue>& queues() const { return queues_; }
    [[nodiscard]] bool waits() const { return waits_; }
    [[nodiscard]] std::uint32_t passes() const { return passes_; }
    /// A mistake of the card or of the explorer. Neither may happen in a run.
    [[nodiscard]] const std::optional<Observation>& fault() const { return fault_; }

  private:
    void end_step(const Observation& entry);

    std::vector<Queue> queues_;
    /// The generation of a frame that has been classified and is not in a chain yet.
    std::optional<std::uint32_t> generation_;
    bool waits_ = false;
    std::uint32_t passes_ = 0;
    std::optional<Observation> fault_;
};

}  // namespace nic::explore
