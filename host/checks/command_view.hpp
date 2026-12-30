#pragma once

#include <cstdint>
#include <optional>

#include "interface/observation.hpp"

namespace nic::checks {

class DeviceView;
class PassView;

/// The execution of the command in the slot, by docs/spec/firmware.md, Control command
/// execution. It begins when a CTRL pass finds a command that is new to this CPU start.
class CommandView {
  public:
    void apply(const Observation& entry, const DeviceView& device, const PassView& cpu);

    /// Whether the command in the slot has an execution.
    [[nodiscard]] bool started() const { return started_; }
    /// The execution began in the open pass.
    [[nodiscard]] bool started_in_this_pass() const { return started_ && fresh_; }
    /// It waits in step 4 or 5 since an earlier pass.
    [[nodiscard]] bool waits() const { return started_ && !fresh_; }
    /// The firmware waits for the tables, also if ABORT or FORCE has emptied the slot since. A
    /// CTRL pass that finds it empty drops nothing. Only a TABLE pass does so when it goes on
    /// (CCX-03), or a CTRL pass that finds another command.
    [[nodiscard]] bool counts_on_command() const { return expected_ && !fresh_; }
    /// COMMITs since the CPU start or the last completion.
    [[nodiscard]] std::uint32_t commits() const { return commits_; }

  private:
    void note_slot(const Observation& entry, const DeviceView& device, const PassView& cpu);

    bool started_ = false;
    bool fresh_ = false;
    /// The number of the command that the firmware has started and not completed or dropped.
    std::optional<std::uint32_t> expected_;
    /// CC_STATE and CC_SEQ as this pass has read them.
    std::optional<bool> full_;
    std::optional<std::uint32_t> number_;
    std::uint32_t commits_ = 0;
};

}  // namespace nic::checks
