#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

#include "host/checks/check.hpp"
#include "host/checks/pass_view.hpp"
#include "host/checks/reconciler_view.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"

namespace nic::checks {

/// CHK-TIME: feeding by LOP-06, the sweep timer of LOP-05, the start limit of
/// STA-02, on demand the 15 ms for a lost event, and from stage 2 on the time of a
/// command (CCX-04). From part 2 of stage 3 on also what follows from the deadlines: a ring
/// stop (QRC-03), a reset (RST-05), the recovery of a stuck queue, and a command that has to
/// wait for one (CCX-05).
class TimeCheck final : public Check {
  public:
    TimeCheck() : Check{CheckId::time} {}

    void observe(const Observation& entry, const Timeline& before) override;

    /// LOP-05 finds a lost event within 15 ms, but only without a saturating load
    /// and as long as its level does not change back.
    void limit_lost_events(bool on) { limit_lost_events_ = on; }
    /// The longest time from the loss of an event to its service so far.
    [[nodiscard]] std::uint64_t longest_loss_ns() const { return longest_loss_ns_; }
    /// How many commands have followed the end of a 20 ms deadline.
    [[nodiscard]] std::uint32_t deadlines() const { return deadlines_; }

  private:
    void check_lost(const Observation& entry, const Timeline& before);
    void check_limit(const Observation& entry);
    void check_command(const Observation& entry, const Timeline& before);
    void note_loss(const Observation& entry, const Timeline& before);
    void note_service(const Observation& entry);
    void check_start(const Observation& entry, const PassView& cpu);
    void check_feed(const Observation& entry, const PassView& cpu);
    void check_pass_end(const Observation& entry, const Timeline& before);
    void check_timer(const Observation& entry, const Timeline& before, std::string_view where);

    // From part 2 of stage 3 on.
    void follow_wishes(const Observation& entry, const DeviceView& device);
    void follow_queues(const Observation& entry, const Timeline& before);
    void follow_stuck_command(const Observation& entry, const Timeline& before);
    void check_bounds(const Observation& entry, const Timeline& before);
    void check_stuck_queues(const Observation& entry, const Timeline& before);
    /// `limit_ns` behind the start, and 15 ms more for each lost event.
    [[nodiscard]] std::uint64_t due(std::uint64_t start_ns, std::uint64_t limit_ns) const;

    bool limit_lost_events_ = false;
    std::array<std::optional<std::uint64_t>, EVENT_COUNT> lost_ns_{};
    std::uint32_t waiting_ = 0;  ///< Number of values in `lost_ns_`.
    std::uint64_t longest_loss_ns_ = 0;
    bool fed_ = false;
    bool ready_ = false;
    bool set_timer_ = false;
    bool timer_fired_ = false;

    /// Since when TBL_OLDEST equals TBL_GEN.
    std::optional<std::uint64_t> table_idle_ns_ = 0;
    /// The last loss of an event that a command needs.
    std::optional<std::uint64_t> command_loss_ns_;
    std::uint64_t now_ns_ = 0;
    std::vector<std::uint64_t> losses_ns_;
    /// Since when the host or a recovery wants a queue stopped, until it is HALTED.
    std::array<std::optional<std::uint64_t>, ReconcilerView::kMaxQueues> stops_ns_{};
    std::optional<std::uint64_t> reset_ns_;
    /// When a command came into the slot whose status is not visible yet, and the queues
    /// that were stopped since.
    std::optional<std::uint64_t> command_ns_;
    /// When the host switched the control queue on last.
    std::uint64_t control_on_ns_ = 0;
    std::uint32_t control_stops_ = 0;
    std::uint32_t other_stops_ = 0;
    std::uint32_t deadlines_ = 0;

    /// The last write, which may be the cause of what follows at its time.
    Observation last_write_;
};

}  // namespace nic::checks
