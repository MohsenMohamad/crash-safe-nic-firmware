#pragma once

#include <cstdint>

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
    /// ABORT has emptied the slot, and no pass has looked at it since. The firmware may
    /// still count on the command.
    [[nodiscard]] bool dropped() const { return dropped_; }
    /// COMMITs since the CPU start or the last completion.
    [[nodiscard]] std::uint32_t commits() const { return commits_; }

  private:
    bool started_ = false;
    bool fresh_ = false;
    bool dropped_ = false;
    std::uint32_t commits_ = 0;
};

}  // namespace nic::checks
