#include "host/checks/suite.hpp"

#include <algorithm>
#include <cstddef>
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

Suite::Suite(Profile profile, const PowerOn& options, Cpu cpu, std::uint32_t stage,
             std::uint32_t part, std::uint32_t card_part)
    : timeline_{profile, options, stage, part, card_part},
      record_{cpu},
      registers_{cpu},
      bank_{ack_},
      members_{{.check = &record_},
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
               {.check = &classifier_, .active = stage >= 2},
               {.check = &ring_, .active = part >= 1},
               // A wrong outcome of a chain is named before the steps that are missing for it.
               {.check = &count_, .active = part >= 1},
               {.check = &chain_, .active = part >= 1},
               {.check = &dma_, .active = part >= 1},
               {.check = &notify_, .active = part >= 1},
               {.check = &wire_, .active = part >= 1},
               {.check = &queue_, .active = cpu == Cpu::firmware && part >= 1},
               {.check = &rate_, .active = cpu == Cpu::firmware && part >= 1},
               {.check = &drain_, .active = part >= 2}},
      queue_coverage_{timeline_.device.numbers().pairs, part} {}

void Suite::observe(const Observation& entry) noexcept {
    timeline_.take_command(entry);
    for (const Member& member : members_) {
        if (member.active) {
            member.check->observe(entry, timeline_);
        }
    }
    waits_.observe(entry, timeline_);
    coverage_.observe(entry, timeline_);
    queue_coverage_.observe(entry, timeline_);
    journal_.observe(entry, timeline_);
    timeline_.apply(entry);
    last_ = entry;
}

void Suite::post_command(std::span<const std::uint8_t> bytes, std::uint64_t now_ns) {
    timeline_.host.post(bytes, timeline_.device.features(), now_ns);
}

void Suite::receive(std::span<const std::uint8_t> bytes, std::uint64_t arrival_ns,
                    std::uint64_t classify_ns) {
    timeline_.host.receive(bytes, arrival_ns, classify_ns);
}

void Suite::hold_old_generation(bool on) { timeline_.host.hold_old_generation(on); }

void Suite::reach(std::uint64_t now_ns) {
    // It stands before the next entry and concerns none of the firmware.
    const Observation at{.number = last_.number + 1,
                         .time_ns = now_ns,
                         .address = 0,
                         .value = 0,
                         .kind = Observed::wait_begin,
                         .guest = 0};
    for (const Member& member : members_) {
        if (member.active) {
            member.check->pass_time(at, timeline_);
        }
    }
    timeline_.rings.advance(now_ns, timeline_.device);
}

void Suite::set_memory(std::span<const GuestRegion> regions, std::uint64_t now_ns) {
    reach(now_ns);
    timeline_.rings.set_memory(regions);
}

void Suite::set_ring(std::uint32_t queue, const RingSetup& ring) {
    timeline_.rings.set_ring(queue, ring);
}

void Suite::ring_doorbell(std::uint32_t queue, std::uint64_t now_ns) {
    reach(now_ns);
    timeline_.rings.ring_doorbell(queue, timeline_.device);
}

void Suite::finish_dma(std::uint64_t chain, DmaStep step, std::uint64_t now_ns) {
    reach(now_ns);
    timeline_.rings.finish_dma(chain, step, timeline_.device);
}

void Suite::expire_coalescing(std::uint32_t queue, std::uint64_t now_ns) {
    reach(now_ns);
    timeline_.rings.expire_coalescing(queue, timeline_.device);
}

void Suite::latency(std::uint64_t chain, DmaStep step, std::uint64_t latency_ns) {
    timeline_.rings.latency(chain, step, latency_ns);
}

void Suite::sent(std::uint64_t time_ns, std::span<const std::byte> frame) {
    wire_.sent(time_ns, frame);
}

void Suite::show_registers(const Stimulus& card, bool at_access) {
    if (timeline_.part == 0 || timeline_.rings.changes() == shown_changes_) {
        return;
    }
    if (count_.compare(last_, timeline_, card, at_access)) {
        shown_changes_ = timeline_.rings.changes();
    }
    ring_.check_base(last_, timeline_, card);
}

void Suite::step(std::uint64_t from_ns, std::uint64_t to_ns) {
    registers_.check_step(last_, from_ns, to_ns);
}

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
        if (const auto& violation = member.check->violation(); member.active && violation) {
            found.push_back(*violation);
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
    for (const CheckId check : needed) {
        // Two members share CHK-REG.
        const bool judged = std::ranges::any_of(members_, [&](const Member& member) {
            return member.active && member.check->id() == check && member.check->samples() != 0;
        });
        if (!judged) {
            idle += (idle.empty() ? "" : ", ") + std::string{name(check)};
        }
    }
    return idle;
}

}  // namespace nic::checks
