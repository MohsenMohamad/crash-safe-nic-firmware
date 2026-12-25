#pragma once

#include <cstdint>
#include <optional>

#include "host/checks/check.hpp"
#include "host/checks/device_view.hpp"
#include "interface/observation.hpp"

namespace nic::checks {

/// CHK-REG: registers, events, timer and watchdog behave as in
/// docs/spec/device-interface.md.
class RegisterCheck final : public Check {
  public:
    RegisterCheck() : Check{CheckId::registers} {}

    void observe(const Observation& entry, const Timeline& before) override;

  private:
    void check_overdue(const Observation& entry, const Timeline& before);
    void check_wait(const Observation& entry, const Timeline& before);
    void check_start(const Observation& entry);
    void check_read(const Observation& entry, const DeviceView& device);
    void check_level(const Observation& entry, const DeviceView& device);
    void check_bits(const Observation& entry, const DeviceView& device);

    /// Event bits or queue bits.
    struct Bits {
        std::uint32_t events = 0;
        std::uint32_t queues = 0;
        [[nodiscard]] bool empty() const { return events == 0 && queues == 0; }
    };

    /// The bits that a change of level at time `now_ns_` still has to set, and those
    /// that were set at this time. Both orders are legal. `now_ns_` is the time of
    /// the last entry.
    Bits owed_;
    Bits given_;
    std::uint64_t now_ns_ = 0;
    /// START_CAUSE after a write that restarts the CPU.
    std::optional<std::uint32_t> restart_;
    /// Since when the end of a wait is due.
    std::optional<std::uint64_t> wait_over_ns_;
    bool started_ = false;
    bool woke_without_event_ = false;
};

}  // namespace nic::checks
