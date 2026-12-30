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
            expected_.reset();
            commits_ = 0;
            break;
        case Observed::pass_begin:
            fresh_ = false;
            full_.reset();
            number_.reset();
            break;
        case Observed::read:
            note_slot(entry, device, cpu);
            if (!started_ && cpu.phase() == Phase::pass && cpu.served() == EVENT_CTRL &&
                entry.address == spec::reg(REG_CC_STATE) && (entry.value & 1U) != 0) {
                started_ = true;
                fresh_ = true;
            }
            break;
        case Observed::write:
            if (device.completes_command(entry)) {
                expected_.reset();
            }
            if (device.completes_command(entry) || device.completes_reset(entry) ||
                device.empties_slot(entry)) {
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

void CommandView::note_slot(const Observation& entry, const DeviceView& device,
                            const PassView& cpu) {
    if (entry.address == spec::reg(REG_CC_STATE)) {
        full_ = (entry.value & 1U) != 0;
    } else if (entry.address == spec::reg(REG_CC_SEQ)) {
        number_ = entry.value;
    } else {
        return;
    }
    const bool other = full_ == true && number_ && number_ != expected_;
    if (cpu.served() == EVENT_CTRL && other) {
        expected_ = number_;
    } else if (cpu.served() == EVENT_TABLE && device.table_is_idle() && (full_ == false || other)) {
        expected_.reset();
    }
}

}  // namespace nic::checks
