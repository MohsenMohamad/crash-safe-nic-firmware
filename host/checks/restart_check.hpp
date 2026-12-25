#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>

#include "host/checks/check.hpp"
#include "host/checks/pass_view.hpp"
#include "interface/observation.hpp"

namespace nic::checks {

/// CHK-RESTART: what a start sequence may write (STA-01), and what the firmware
/// does on hardware that it was not written for.
class RestartCheck final : public Check {
  public:
    RestartCheck() : Check{CheckId::restart} {}

    void observe(const Observation& entry, const Timeline& before) override;

  private:
    void check_start_write(const Observation& entry, const Timeline& before);
    void check_wrong_hardware(const Observation& entry, const Timeline& before);

    bool failed_written_ = false;
};

/// The first entry at which two records differ, with both sides (FWK-01, SYS-02).
[[nodiscard]] std::optional<std::string> first_difference(std::span<const Observation> one,
                                                          std::span<const Observation> other);

}  // namespace nic::checks
