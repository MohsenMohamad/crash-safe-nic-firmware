#include "host/checks/suite.hpp"

#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "host/checks/bank.hpp"
#include "host/checks/check.hpp"
#include "host/checks/device_view.hpp"
#include "host/checks/pass_view.hpp"
#include "host/checks/record_check.hpp"
#include "interface/observation.hpp"
#include "interface/testbench.hpp"

namespace nic::checks {

Suite::Suite(Profile profile, const PowerOn& options, Cpu cpu, std::uint32_t stage)
    : timeline_{profile, options, stage, 0},
      record_{cpu},
      registers_{cpu},
      bank_{ack_},
      members_{{{.check = &record_},
                {.check = &registers_},
                {.check = &loop_, .active = cpu == Cpu::firmware},
                {.check = &time_, .active = cpu == Cpu::firmware},
                {.check = &trace_, .active = cpu == Cpu::firmware},
                {.check = &host_, .active = cpu == Cpu::firmware},
                {.check = &restart_, .active = cpu == Cpu::firmware},
                // CHK-ACK stands before CHK-BANK, which asks it about the same entry.
                {.check = &ack_, .active = cpu == Cpu::firmware && stage >= 2},
                {.check = &bank_, .active = cpu == Cpu::firmware && stage >= 2},
                {.check = &window_, .active = cpu == Cpu::firmware && stage >= 2},
                {.check = &classifier_, .active = stage >= 2}}} {}

void Suite::observe(const Observation& entry) noexcept {
    for (const Member& member : members_) {
        if (member.active) {
            member.check->observe(entry, timeline_);
        }
    }
    waits_.observe(entry, timeline_);
    coverage_.observe(entry, timeline_);
    journal_.observe(entry, timeline_);
    timeline_.apply(entry);
}

void Suite::post_command(std::span<const std::uint8_t> bytes, std::uint64_t now_ns) {
    timeline_.host.post(bytes, timeline_.device.features(), now_ns);
}

void Suite::receive(std::span<const std::uint8_t> bytes, std::uint64_t arrival_ns,
                    std::uint64_t classify_ns) {
    timeline_.host.receive(bytes, arrival_ns, classify_ns);
}

void Suite::hold_old_generation(bool on) { timeline_.host.hold_old_generation(on); }

void Suite::show_bank(const Stimulus& card) {
    show_bank(read_bank(card, timeline_.device.numbers()));
}

void Suite::show_bank(BankWords words) {
    timeline_.host.show_bank(timeline_.device.generation(), std::move(words));
}

bool Suite::require(bool legal, std::string_view call, std::string_view limit, std::string actual) {
    if (!legal) {
        record_.reject(call, limit, std::move(actual));
    }
    return legal;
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
