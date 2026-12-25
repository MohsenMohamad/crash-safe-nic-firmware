#include "host/checks/suite.hpp"

#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <vector>

#include "host/checks/check.hpp"
#include "host/checks/device_view.hpp"
#include "host/checks/pass_view.hpp"
#include "host/checks/record_check.hpp"
#include "interface/observation.hpp"
#include "interface/testbench.hpp"

namespace nic::checks {

Suite::Suite(Profile profile, const PowerOn& options, Cpu cpu)
    : timeline_{.device = DeviceView{profile, options}, .cpu = {}},
      record_{cpu},
      members_{{{.check = &record_},
                {.check = &registers_},
                {.check = &loop_, .active = cpu == Cpu::firmware},
                {.check = &time_, .active = cpu == Cpu::firmware},
                {.check = &trace_, .active = cpu == Cpu::firmware},
                {.check = &host_, .active = cpu == Cpu::firmware},
                {.check = &restart_, .active = cpu == Cpu::firmware}}} {}

void Suite::observe(const Observation& entry) noexcept {
    for (const Member& member : members_) {
        if (member.active) {
            member.check->observe(entry, timeline_);
        }
    }
    waits_.observe(entry, timeline_);
    journal_.observe(entry, timeline_);
    timeline_.apply(entry);
}

void Suite::finish(const Tally& seen) { record_.finish(seen); }

void Suite::judge(bool on) {
    for (const Member& member : members_) {
        if (member.check->id() != CheckId::harness) {
            member.check->judge(on);
        }
    }
}

void Suite::leave_out(CheckId check) {
    for (Member& member : members_) {
        member.active = member.active && member.check->id() != check;
    }
}

std::vector<Violation> Suite::violations() const {
    std::vector<Violation> found;
    for (const Member& member : members_) {
        if (member.active && member.check->violation()) {
            found.push_back(*member.check->violation());
        }
    }
    std::ranges::stable_sort(found, {}, &Violation::entry);
    return found;
}

std::string Suite::report() const {
    std::string lines;
    for (const Violation& violation : violations()) {
        lines += to_string(violation) + "\n";
    }
    return lines;
}

std::string Suite::idle_checks(std::initializer_list<CheckId> needed) const {
    std::string idle;
    for (const Member& member : members_) {
        if (std::ranges::contains(needed, member.check->id()) &&
            (!member.active || member.check->samples() == 0)) {
            idle += (idle.empty() ? "" : ", ") + std::string{name(member.check->id())};
        }
    }
    return idle;
}

}  // namespace nic::checks
