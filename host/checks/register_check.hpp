#pragma once

#include <cstdint>
#include <optional>

#include "host/checks/check.hpp"
#include "host/checks/device_view.hpp"
#include "host/checks/host_view.hpp"
#include "host/checks/record_check.hpp"
#include "interface/observation.hpp"

namespace nic::checks {

/// CHK-REG: registers, events, timer and watchdog behave as in
/// docs/spec/device-interface.md.
class RegisterCheck final : public Check {
  public:
    /// Only a firmware must not misuse the settings and the slot. A test may.
    explicit RegisterCheck(Cpu cpu) : Check{CheckId::registers}, cpu_{cpu} {}

    void observe(const Observation& entry, const Timeline& before) override;
    /// Under the guest clock the card goes on until `to_ns` (BEH-05). The accesses of a pass
    /// may have brought it further already.
    void check_step(const Observation& last, std::uint64_t from_ns, std::uint64_t to_ns);

  private:
    void check_overdue(const Observation& entry, const Timeline& before);
    void check_wait(const Observation& entry, const Timeline& before);
    void check_start(const Observation& entry);
    void check_read(const Observation& entry, const DeviceView& device);
    void check_level(const Observation& entry, const DeviceView& device);
    void check_bits(const Observation& entry, const DeviceView& device);
    void owe(std::uint32_t events, std::uint32_t queues);

    // From stage 2 on.
    void check_stage_2(const Observation& entry, const Timeline& before);
    void check_settled(const Observation& entry, const Timeline& before);
    void check_access(const Observation& entry, const Timeline& before);
    void check_misuse(const Observation& entry, const DeviceView& device);
    void check_command_window(const Observation& entry, const HostView& host);
    void check_slot_level(const Observation& entry, const Timeline& before);
    void check_frames_due(const Observation& entry, const HostView& host);
    void check_frame(const Observation& entry, const Timeline& before);
    void check_shown_bank(const Observation& entry, const Timeline& before);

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

    Cpu cpu_;
    /// When the last classification began.
    std::optional<std::uint64_t> frame_began_ns_;
    std::uint64_t banks_seen_ = 0;
};

}  // namespace nic::checks
