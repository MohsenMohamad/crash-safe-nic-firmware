#include "host/checks/command_view.hpp"

#include "host/checks/device_view.hpp"
#include "host/checks/pass_view.hpp"
#include "host/checks/spec.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"

namespace nic::checks {

void CommandView::apply(const Observation& entry, const DeviceView& device, const PassView& cpu) {
    switch (entry.kind) {
        case Observed::cpu_start:
            started_ = false;
            dropped_ = false;
            commits_ = 0;
            break;
        case Observed::pass_begin:
            fresh_ = false;
            break;
        case Observed::read:
            if (entry.address == spec::reg(REG_CC_STATE) &&
                (cpu.served() == EVENT_CTRL || cpu.served() == EVENT_TABLE)) {
                dropped_ = false;
            }
            if (!started_ && cpu.phase() == Phase::pass && cpu.served() == EVENT_CTRL &&
                entry.address == spec::reg(REG_CC_STATE) && (entry.value & 1U) != 0) {
                started_ = true;
                fresh_ = true;
            }
            break;
        case Observed::write:
            if (device.completes_command(entry) || device.completes_reset(entry)) {
                started_ = false;
                commits_ = 0;
            } else if (device.empties_slot(entry)) {
                dropped_ = true;
                started_ = false;
                commits_ = 0;
            } else if (device.commits(entry)) {
                ++commits_;
            }
            break;
        default:
            break;
    }
}

}  // namespace nic::checks
