#include "host/checks/journal.hpp"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <vector>

#include "host/checks/pass_view.hpp"
#include "host/checks/spec.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"

namespace nic::checks {

std::optional<std::uint32_t> PassRecord::read(std::uint32_t address) const {
    const auto found = std::ranges::find_if(
        accesses, [&](const Access& access) { return !access.write && access.address == address; });
    return found == accesses.end() ? std::nullopt : std::optional{found->value};
}

std::vector<std::uint32_t> PassRecord::written(std::uint32_t address) const {
    std::vector<std::uint32_t> values;
    for (const Access& access : accesses) {
        if (access.write && access.address == address) {
            values.push_back(access.value);
        }
    }
    return values;
}

std::vector<std::uint32_t> StartRecord::events(std::uint64_t first, std::uint64_t last) const {
    std::vector<std::uint32_t> events;
    for (const PassRecord& pass : passes) {
        if (pass.event && pass.run >= first && pass.run <= last) {
            events.push_back(*pass.event);
        }
    }
    return events;
}

const PassRecord* StartRecord::run(std::uint64_t number) const {
    const auto found = std::ranges::find(passes, number, &PassRecord::run);
    return found == passes.end() ? nullptr : &*found;
}

namespace {

PassRecord record_of(const PassView& cpu) {
    PassRecord record;
    record.run = cpu.served() ? cpu.runs() : 0;
    record.event = cpu.served();
    record.time = cpu.pass_time();
    record.queues = cpu.served_queues();
    record.accesses.assign(cpu.accesses().begin(), cpu.accesses().end());
    record.pending = record.read(spec::reg(REG_EV_PENDING)).value_or(0);
    record.swept = cpu.sweeps();
    return record;
}

}  // namespace

void Journal::observe(const Observation& entry, const Timeline& before) {
    const PassView& cpu = before.cpu;
    switch (entry.kind) {
        case Observed::cpu_start:
            starts_.push_back(
                {.cause = entry.value, .time_ns = entry.time_ns, .sequence = {}, .passes = {}});
            break;
        case Observed::pass_begin:
            if (cpu.phase() == Phase::start && !starts_.empty()) {
                starts_.back().sequence = record_of(cpu);
            }
            break;
        case Observed::pass_end:
            ++passes_;
            sweeps_ += cpu.sweeps() ? 1U : 0U;
            if (keep_ && !starts_.empty()) {
                starts_.back().passes.push_back(record_of(cpu));
            }
            break;
        case Observed::write:
            if (entry.address == spec::reg(REG_WDOG_FEED)) {
                ++feeds_;
                last_feed_ns_ = entry.time_ns;
            }
            break;
        case Observed::lost:
            ++losses_;
            last_loss_ns_ = entry.time_ns;
            break;
        default:
            break;
    }
}

}  // namespace nic::checks
