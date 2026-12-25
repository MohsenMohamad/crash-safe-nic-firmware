#include "host/checks/wait_meter.hpp"

#include <algorithm>
#include <bit>
#include <cstdint>

#include "host/checks/pass_view.hpp"
#include "host/checks/spec.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"

namespace nic::checks {

void WaitMeter::observe(const Observation& entry, const Timeline& before) {
    const PassView& cpu = before.cpu;
    // The run of the open pass, also before it has served. An idle pass has none:
    // what comes after its read of EV_PENDING waits for the next run.
    const bool undecided = cpu.phase() == Phase::pass && !cpu.served();
    const bool will_run = undecided && !cpu.choice().idle && cpu.choice().events != 0;
    switch (entry.kind) {
        case Observed::cpu_start:
            waiting_ = {};
            begin(spec::kEventsAfterStart, entry, 0);
            break;
        case Observed::pending: {
            const std::uint32_t events = entry.address == spec::reg(REG_QUEUE_PENDING)
                                             ? spec::bit(EVENT_QUEUE)
                                             : entry.value & spec::kClearableEvents;
            begin(events, entry, cpu.runs() + (will_run ? 1 : 0));
            break;
        }
        case Observed::write:
            if (undecided && entry.address == spec::reg(REG_QUEUE_PENDING)) {
                end(EVENT_QUEUE, entry, cpu.runs() + 1);
            } else if (undecided && entry.address == spec::reg(REG_EV_PENDING)) {
                if (const auto cleared = entry.value & spec::kClearableEvents; cleared != 0) {
                    end(static_cast<std::uint32_t>(std::countr_zero(cleared)), entry,
                        cpu.runs() + 1);
                }
            }
            break;
        default:
            break;
    }
}

void WaitMeter::begin(std::uint32_t events, const Observation& entry, std::uint64_t run) {
    for (std::uint32_t event = 0; event < EVENT_COUNT; ++event) {
        if ((events & spec::bit(event)) != 0 && !waiting_.at(event)) {
            waiting_.at(event) = Wait{.run = run, .since_ns = entry.time_ns};
        }
    }
}

void WaitMeter::end(std::uint32_t event, const Observation& entry, std::uint64_t run) {
    if (const auto wait = waiting_.at(event)) {
        Longest& longest = longest_.at(event);
        longest.runs = std::max(longest.runs, run - wait->run);
        longest.ns = std::max(longest.ns, entry.time_ns - wait->since_ns);
        ++longest.count;
        waiting_.at(event).reset();
    }
}

std::uint64_t WaitMeter::open_runs(const PassView& cpu) const {
    std::uint64_t runs = 0;
    for (const auto& wait : waiting_) {
        if (wait) {
            runs = std::max(runs, cpu.runs() - std::min(cpu.runs(), wait->run));
        }
    }
    return runs;
}

}  // namespace nic::checks
