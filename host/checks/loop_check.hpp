#pragma once

#include <array>
#include <cstdint>

#include "host/checks/check.hpp"
#include "host/checks/pass_view.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"

namespace nic::checks {

/// CHK-LOOP: the served event, clear before read, the levels that each handler and
/// the sweep read, accesses per pass. Rules LOP-01, LOP-02, LOP-04, LOP-05, DEV-05.
class LoopCheck final : public Check {
  public:
    LoopCheck() : Check{CheckId::loop} {}

    void observe(const Observation& entry, const Timeline& before) override;

    /// Passes in which this event was served and judged.
    [[nodiscard]] std::uint64_t served(std::uint32_t event) const { return served_.at(event); }
    [[nodiscard]] std::uint64_t sweeps() const { return sweeps_; }

  private:
    void check_access(const Observation& entry, const Timeline& before);
    void check_first_write(const Observation& entry, const Timeline& before);
    void check_later_write(const Observation& entry, const Timeline& before);
    void check_selection(const Observation& entry, const PassView& cpu, std::uint32_t event);
    void check_queues(const Observation& entry, const Timeline& before);
    void check_idle(const Observation& entry, const PassView& cpu);
    void check_early_reads(const Observation& entry, const Timeline& before, std::uint32_t event);
    void check_handler(const Observation& entry, const Timeline& before);
    void check_misuse(const Observation& entry, const PassView& cpu);
    void check_execution(const Observation& entry, const Timeline& before);
    void check_repeated_read(const Observation& entry, const PassView& cpu);

    std::array<std::uint64_t, EVENT_COUNT> served_{};
    std::uint64_t sweeps_ = 0;
    bool waited_ = false;
};

}  // namespace nic::checks
