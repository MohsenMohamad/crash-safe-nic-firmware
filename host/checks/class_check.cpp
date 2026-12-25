#include "host/checks/class_check.hpp"

#include <cstdint>
#include <format>
#include <string>
#include <utility>
#include <vector>

#include "host/checks/bank.hpp"
#include "host/checks/check.hpp"
#include "host/checks/pass_view.hpp"
#include "host/checks/spec.hpp"
#include "host/reference/classifier.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"

namespace nic::checks {
namespace {

constexpr std::uint64_t kControlVlan = std::uint64_t{1} << 19U;

}  // namespace

void ClassCheck::observe(const Observation& entry, const Timeline& before) {
    std::erase_if(ended_, [&](const Ended& ended) { return judge_frame(ended, before); });
    if (entry.kind == Observed::classify_begin) {
        const auto link = before.device.value(spec::reg(REG_LINK_STATE), entry.time_ns);
        open_[entry.address] = {
            .generation = entry.value,
            .conditions = {.link_up = (link.value_or(0) & 1U) != 0,
                           .vlan_filter = (before.device.features() & kControlVlan) != 0}};
    } else if (entry.kind == Observed::classify_end) {
        const auto open = open_.find(entry.address);
        const auto frame = before.host.frames().find(entry.address);
        if (open == open_.end() || frame == before.host.frames().end()) {
            return;
        }
        Ended ended{.end = entry, .frame = frame->second, .open = open->second};
        open_.erase(open);
        if (!judge_frame(ended, before)) {
            ended_.push_back(std::move(ended));
        }
    }
}

/// Returns whether the bank is known.
bool ClassCheck::judge_frame(const Ended& ended, const Timeline& before) {
    const Bank* bank = before.host.bank(ended.open.generation);
    if (bank == nullptr) {
        return false;
    }
    if (bank->problem) {
        return true;
    }
    sampled();
    ++outcomes_[ended.end.value];
    const auto outcome = classify(ended.frame.bytes, ended.open.conditions, bank->settings);
    const std::uint32_t expected =
        outcome.drop ? DROP_BASE + std::to_underlying(*outcome.drop) : outcome.pair;
    if (ended.end.value != expected) {
        fail(ended.end, "RXC-01",
             std::format("outcome of frame {}, {}", ended.end.address, outcome.reason),
             hex(expected), hex(ended.end.value));
    }
    return true;
}

}  // namespace nic::checks
