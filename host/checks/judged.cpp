#include "host/checks/judged.hpp"

#include <cstdint>
#include <string>

#include "host/checks/check.hpp"
#include "host/checks/pass_view.hpp"
#include "host/checks/record_check.hpp"
#include "host/checks/spec.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"

namespace nic::checks {
namespace {

bool is_completion(const nic::Access& access) {
    return access.write && access.address == spec::reg(REG_CC_DONE);
}

/// COMMIT is the only value of TBL_CTL that changes the active bank.
bool is_commit(const nic::Access& access) {
    return access.write && access.address == spec::reg(REG_TBL_CTL) && access.value == 2;
}

std::string open_work(const Timeline& timeline) {
    std::string open;
    const auto add = [&](bool left, const std::string& what) {
        if (left) {
            open += (open.empty() ? "" : ", ") + what;
        }
    };
    add(!timeline.host.frames().empty(), "a frame in classification");
    add(timeline.host.command().has_value(), "a command in the slot");
    add(!timeline.device.table_is_idle(), "an old generation");
    add(timeline.device.events() != 0, "events " + event_names(timeline.device.events()));
    return open;
}

}  // namespace

template <typename Card>
bool Judged<Card>::completes(const nic::Access& access) {
    return is_completion(access);
}

template <typename Card>
bool Judged<Card>::commits(const nic::Access& access) {
    return is_commit(access);
}

template <typename Card>
std::string Judged<Card>::unfinished_work(const Timeline& timeline) {
    return open_work(timeline);
}

template class Judged<Machine>;
template class Judged<Device>;

JudgedMachine::JudgedMachine(Profile profile, const PowerOn& options, const Judgement& judgement,
                             const Make& make, Scheduler* scheduler, Observer* observer)
    : Judged{profile, options, Cpu::firmware, judgement},
      scheduler_{scheduler},
      observer_{observer} {
    own(make(profile, options, *this, *this));
}

void JudgedMachine::observe(const Observation& entry) noexcept {
    suite().observe(entry);
    if (observer_ != nullptr) {
        observer_->observe(entry);
    }
}

void JudgedMachine::before(const nic::Access& access, Stimulus& stimulus) noexcept {
    before_access(access, stimulus);
    if (scheduler_ != nullptr) {
        scheduler_->before(access, *this);
    }
}

void JudgedMachine::after(const nic::Access& access, Stimulus& stimulus) noexcept {
    after_access(access, stimulus);
    if (scheduler_ != nullptr) {
        scheduler_->after(access, *this);
    }
}

JudgedDevice::JudgedDevice(Profile profile, const PowerOn& options, const Judgement& judgement,
                           const Make& make, Observer* observer)
    : Judged{profile, options, Cpu::test, judgement}, observer_{observer} {
    own(make(profile, options, *this));
}

std::uint32_t JudgedDevice::read(std::uint32_t address) {
    const std::uint32_t value = card().read(address);
    after_access({.address = address, .value = value, .write = false}, card());
    return value;
}

void JudgedDevice::write(std::uint32_t address, std::uint32_t value) {
    const nic::Access access{.address = address, .value = value, .write = true};
    before_access(access, card());
    card().write(address, value);
    after_access(access, card());
}

void JudgedDevice::observe(const Observation& entry) noexcept {
    suite().observe(entry);
    if (observer_ != nullptr) {
        observer_->observe(entry);
    }
}

}  // namespace nic::checks
