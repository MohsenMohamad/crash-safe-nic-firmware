#pragma once

#include <cstdint>
#include <optional>

#include "host/checks/check.hpp"
#include "host/checks/pass_view.hpp"
#include "interface/observation.hpp"

namespace nic::checks {

/// CHK-HOST: what the host sees of the firmware. In stage 1 these are the offered
/// features (HIF-01) and the link state (LNK-01), from stage 2 on also the configuration
/// space.
class HostCheck final : public Check {
  public:
    HostCheck() : Check{CheckId::host} {}

    void observe(const Observation& entry, const Timeline& before) override;

  private:
    void check_ready(const Observation& entry, const Timeline& before);
    void check_status(const Observation& entry);
    void check_link_pass(const Observation& entry, const Timeline& before);
    void check_config(const Observation& entry, const Timeline& before);

    /// The LINK_STATE value that the firmware read last.
    std::optional<std::uint32_t> link_;
    /// The word of the configuration space that was read last.
    Observation config_;
};

}  // namespace nic::checks
