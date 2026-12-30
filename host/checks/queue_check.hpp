#pragma once

#include <cstdint>
#include <optional>

#include "host/checks/check.hpp"
#include "host/checks/pass_view.hpp"
#include "host/checks/spec.hpp"
#include "interface/observation.hpp"

namespace nic::checks {

/// CHK-QUEUE: the command table recomputed from what the pass has read (QRC-01). An illegal
/// command must be one that was legal by those reads, and the race that the device names is
/// worked out again. Before part 2 only the commands of DISABLED are judged.
class QueueCheck final : public Check {
  public:
    QueueCheck() : Check{CheckId::queue} {}

    void observe(const Observation& entry, const Timeline& before) override;

  private:
    void check_refused(const Observation& entry);
    void check_command(const Observation& entry, const Timeline& before, std::uint32_t queue);
    void check_calls(const Observation& entry, const Timeline& before);
    void check_ages(const Observation& entry, const Timeline& before);
    void follow(const Observation& entry);

    /// RESET_REQ was raised behind the last read of HOST_STATE.
    bool reset_since_ = false;
    /// The illegal command that needs its `refused`, with the race that explains it.
    std::optional<Observation> refused_;
    std::uint32_t explained_ = 0;
};

/// CHK-RATE: the floor before each START and RESUME of a TX queue (QRC-04), and never more than the
/// link rate for all queues together.
class RateCheck final : public Check {
  public:
    RateCheck() : Check{CheckId::rate} {}

    void observe(const Observation& entry, const Timeline& before) override;

  private:
    void check_write(const Observation& entry, const Timeline& before,
                     const spec::QueueRegister& written);
};

}  // namespace nic::checks
