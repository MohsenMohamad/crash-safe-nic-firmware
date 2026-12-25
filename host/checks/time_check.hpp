#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string_view>

#include "host/checks/check.hpp"
#include "host/checks/pass_view.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"

namespace nic::checks {

/// CHK-TIME: feeding by LOP-06, the sweep timer of LOP-05, the start limit of
/// STA-02, on demand the 15 ms for a lost event, and from stage 2 on the time of a
/// command (CCX-04).
class TimeCheck final : public Check {
  public:
    TimeCheck() : Check{CheckId::time} {}

    void observe(const Observation& entry, const Timeline& before) override;

    /// LOP-05 finds a lost event within 15 ms, but only without a saturating load
    /// and as long as its level does not change back.
    void limit_lost_events(bool on) { limit_lost_events_ = on; }
    /// The longest time from the loss of an event to its service so far.
    [[nodiscard]] std::uint64_t longest_loss_ns() const { return longest_loss_ns_; }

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
    /// The last write, which may be the cause of what follows at its time.
    Observation last_write_;
};

}  // namespace nic::checks
