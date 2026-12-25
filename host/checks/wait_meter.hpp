#pragma once

#include <array>
#include <cstdint>
#include <optional>

#include "host/checks/pass_view.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"

namespace nic::checks {

/// The longest wait of each event for the gate of stage 1: from the setting of a
/// clear bit in EV_PENDING to the write that serves it. Runs are counted after the
/// pass in which the bit was set. A CPU start sets the bits anew.
class WaitMeter {
  public:
    struct Longest {
        std::uint64_t runs = 0;
        std::uint64_t ns = 0;
        std::uint64_t count = 0;  ///< Number of waits that ended.
    };

    void observe(const Observation& entry, const Timeline& before);
    [[nodiscard]] const Longest& longest(std::uint32_t event) const { return longest_.at(event); }
    /// Runs that an event which still waits has waited so far, the longest one.
    [[nodiscard]] std::uint64_t open_runs(const PassView& cpu) const;

  private:
    struct Wait {
        std::uint64_t run = 0;
        std::uint64_t since_ns = 0;
    };

    void begin(std::uint32_t events, const Observation& entry, std::uint64_t run);
    void end(std::uint32_t event, const Observation& entry, std::uint64_t run);

    std::array<std::optional<Wait>, EVENT_COUNT> waiting_{};
    std::array<Longest, EVENT_COUNT> longest_{};
};

}  // namespace nic::checks
