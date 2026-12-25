#pragma once

#include <cstdint>
#include <optional>

#include "host/checks/check.hpp"
#include "host/checks/pass_view.hpp"
#include "interface/observation.hpp"

namespace nic::checks {

/// CHK-TRACE: the trace in retained RAM equals the observed actions (TRC-01).
/// Records of actions that later stages add are accepted if their time is right.
class TraceCheck final : public Check {
  public:
    TraceCheck() : Check{CheckId::trace} {}

    void observe(const Observation& entry, const Timeline& before) override;

    /// Records of code 1 and 2 that were compared.
    [[nodiscard]] std::uint64_t records() const { return records_; }

  private:
    void check_header(const Observation& entry, const Timeline& before);
    void check_count(const Observation& entry, const Timeline& before);
    void check_record(const Observation& entry, const Timeline& before, std::uint32_t index);
    void check_slot(const Observation& entry, const Timeline& before);
    void check_end(const Observation& entry, const Timeline& before);

    std::uint64_t records_ = 0;
    /// The second word of the record that this start or pass still has to write.
    std::optional<std::uint32_t> expected_;
    /// The magic was wrong, and the count was set to 0 for the repair.
    bool emptied_ = false;
};

}  // namespace nic::checks
