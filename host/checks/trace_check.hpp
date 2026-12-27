#pragma once

#include <cstdint>
#include <deque>
#include <map>

#include "host/checks/check.hpp"
#include "host/checks/pass_view.hpp"
#include "interface/observation.hpp"

namespace nic::checks {

/// CHK-TRACE: the trace in retained RAM equals the observed actions (TRC-01).
/// Records of actions that later stages add are accepted if their time is right. From
/// stage 2 on the start and the end of a command have their records.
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
    void follow_command(const Observation& entry, const Timeline& before);
    void follow_queues(const Observation& entry, const Timeline& before);

    std::uint64_t records_ = 0;
    /// The second words of the records that this start or pass still has to write, in
    /// their order.
    std::deque<std::uint32_t> expected_;
    /// Records 3 that the open pass has written, less its queue commands. The record may
    /// come first.
    std::map<std::uint32_t, std::int32_t> queue_commands_;
    /// The magic was wrong, and the count was set to 0 for the repair.
    bool emptied_ = false;
};

}  // namespace nic::checks
