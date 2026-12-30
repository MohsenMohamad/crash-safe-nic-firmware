#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <vector>

#include "host/checks/settings_view.hpp"
#include "host/checks/spec.hpp"
#include "host/reference/settings.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"

namespace nic::checks {

/// The register contents that follow from the record so far, by the rules of
/// docs/spec/device-interface.md.
class DeviceView {
  public:
    /// The settings, the command slot and frames belong to stage 2, and `part` 1 of stage 3
    /// adds the queues and the end of a reset. Before that a write to them only makes the
    /// level unknown.
    DeviceView(Profile profile, const PowerOn& options, std::uint32_t stage = 1,
               std::uint32_t part = 0);

    void apply(const Observation& entry);

    /// What a read of this address gives at this time, if the record says it.
    [[nodiscard]] std::optional<std::uint32_t> value(std::uint32_t address,
                                                     std::uint64_t time_ns) const;
    [[nodiscard]] std::uint32_t events() const;
    [[nodiscard]] std::uint32_t queues() const { return queues_; }
    [[nodiscard]] std::uint32_t time_us(std::uint64_t time_ns) const;
    [[nodiscard]] const spec::Numbers& numbers() const { return numbers_; }
    /// The sizes that HW_CAPS shows to the firmware.
    [[nodiscard]] const reference::Limits& limits() const { return limits_; }
    /// Whether the firmware finds the hardware that it was written for.
    [[nodiscard]] bool identity_matches() const { return identity_matches_; }

    [[nodiscard]] std::uint32_t timer_compare() const { return timer_compare_; }
    [[nodiscard]] bool timer_armed() const { return timer_due_ns_.has_value(); }
    /// When the armed timer fires.
    [[nodiscard]] std::optional<std::uint64_t> timer_due_ns() const { return timer_due_ns_; }
    [[nodiscard]] std::uint64_t watchdog_due_ns() const { return watchdog_due_ns_; }

    // From stage 2 on.
    [[nodiscard]] std::uint32_t stage() const { return stage_; }
    [[nodiscard]] const SettingsView& settings() const { return settings_; }
    [[nodiscard]] std::uint64_t features() const;
    [[nodiscard]] std::uint32_t generation() const { return now(REG_TBL_GEN); }
    /// Whether TBL_OLDEST equals TBL_GEN.
    [[nodiscard]] bool table_is_idle() const { return now(REG_TBL_OLDEST) == generation(); }
    /// The oldest generation that a frame holds, or TBL_GEN.
    [[nodiscard]] std::uint32_t oldest_held() const { return oldest_held(generation()); }
    [[nodiscard]] bool slot_is_full() const { return (now(REG_CC_STATE) & 1U) != 0; }
    /// A CC_DONE that the hardware takes.
    [[nodiscard]] bool completes_command(const Observation& entry) const;
    /// A write that the hardware refuses, so that it sets a bit of ERR_STICKY.
    [[nodiscard]] std::uint32_t misuse_of(const Observation& entry) const;
    /// A COMMIT that takes effect.
    [[nodiscard]] bool commits(const Observation& entry) const;
    /// The event bits that the hardware sets because this write changes a level.
    [[nodiscard]] std::uint32_t events_caused_by(const Observation& entry) const;

    // From part 1 of stage 3 on.
    [[nodiscard]] std::uint32_t part() const { return part_; }
    [[nodiscard]] std::uint32_t queue_state(std::uint32_t queue) const {
        return now(REG_QUEUE_BASE + (queue * REG_QUEUE_STRIDE) + REG_Q_STATE);
    }
    [[nodiscard]] bool host_enabled(std::uint32_t queue) const {
        return (now(REG_QUEUE_BASE + (queue * REG_QUEUE_STRIDE) + REG_Q_HOST) & 1U) != 0;
    }
    [[nodiscard]] bool driver_ok() const { return now(REG_HOST_STATE) == spec::kDriverOk; }
    [[nodiscard]] bool reset_requested() const {
        return (now(REG_HOST_STATE) & spec::kResetRequest) != 0;
    }
    /// A command that a queue takes. Before part 2 only START is one.
    struct QueueCommand {
        std::uint32_t queue = 0;
        std::uint32_t command = 0;

        [[nodiscard]] bool runs() const {
            return command == spec::kStartQueue || command == spec::kResumeQueue;
        }
    };
    [[nodiscard]] std::optional<QueueCommand> accepted(const Observation& entry) const;
    /// ABORT of the control queue while a command is in the slot (QUE-07).
    [[nodiscard]] bool empties_slot(const Observation& entry) const;
    /// The last chain has gone at the moment of STOP or ABORT itself.
    void halt(std::uint32_t queue);
    /// A RESET_DONE that the hardware takes (QUE-05).
    [[nodiscard]] bool completes_reset(const Observation& entry) const;

  private:
    /// A register that the checks follow. It has no value while only a read can tell.
    struct Cell {
        bool followed = false;
        std::optional<std::uint32_t> value;
    };

    [[nodiscard]] Cell* cell(std::uint32_t address);
    [[nodiscard]] const Cell* cell(std::uint32_t address) const;
    void set(std::uint32_t offset, std::optional<std::uint32_t> value);
    void start(const Observation& entry);
    void write(const Observation& entry);
    void write_register(std::uint32_t offset, const Observation& entry);
    void write_stage_2(std::uint32_t offset, const Observation& entry);
    void write_queue(const Observation& entry);
    [[nodiscard]] bool legal(const QueueCommand& given) const;
    void arm(std::uint64_t time_ns);
    /// The value of a register that is always known from stage 2 on.
    [[nodiscard]] std::uint32_t now(std::uint32_t offset) const;
    [[nodiscard]] std::uint32_t oldest_held(std::uint32_t generation) const;

    spec::Numbers numbers_;
    std::uint32_t first_time_us_;
    reference::Limits limits_;
    std::uint32_t stage_;
    std::uint32_t part_;
    bool identity_matches_;
    std::vector<Cell> registers_;
    std::vector<Cell> retained_;
    std::uint32_t boot_count_ = 0;
    std::uint32_t events_ = 0;
    std::uint32_t queues_ = 0;
    std::uint32_t timer_compare_ = 0;
    std::optional<std::uint64_t> timer_due_ns_;
    std::uint64_t watchdog_due_ns_ = 0;
    SettingsView settings_;
    std::map<std::uint32_t, std::uint32_t> held_;  ///< Generation by frame.
};

}  // namespace nic::checks
