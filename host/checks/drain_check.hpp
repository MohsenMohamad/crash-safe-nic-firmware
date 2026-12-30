#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include "host/checks/check.hpp"
#include "host/checks/pass_view.hpp"
#include "interface/observation.hpp"
#include "interface/testbench.hpp"

namespace nic::checks {

/// CHK-DRAIN: the shutdown of docs/verification/plan.md. The host has stopped new work and
/// let every deadline expire. Then nothing is in flight or pending, by the record and by the
/// registers of the card, and both packet equations hold (BEH-03, BEH-04).
class DrainCheck final : public Check {
  public:
    DrainCheck() : Check{CheckId::drain} {}

    void observe(const Observation& /*entry*/, const Timeline& /*before*/) override {}
    /// Judges the card as it stands behind `last`.
    void shut_down(const Observation& last, const Timeline& now, const Stimulus& card);

  private:
    void check_queues(const Observation& last, const Timeline& now, const Stimulus& card);
    void require_none(const Observation& last, bool left, std::string_view what,
                      std::string actual);
    void check_equation(const Observation& last, const Stimulus& card, std::string_view rule,
                        std::uint32_t all, std::span<const std::uint32_t> outcomes);
};

/// What is still open by the record. Empty behind a complete shutdown.
[[nodiscard]] std::string open_work(const Timeline& timeline);

}  // namespace nic::checks
