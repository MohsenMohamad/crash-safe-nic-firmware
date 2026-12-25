#include "host/checks/host_check.hpp"

#include <algorithm>
#include <cstdint>
#include <format>
#include <string>

#include "host/checks/check.hpp"
#include "host/checks/pass_view.hpp"
#include "host/checks/spec.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"

namespace nic::checks {

void HostCheck::observe(const Observation& entry, const Timeline& before) {
    if (!before.device.identity_matches()) {
        return;
    }
    switch (entry.kind) {
        case Observed::cpu_start:
            link_.reset();
            break;
        case Observed::read:
            if (entry.address == spec::reg(REG_LINK_STATE)) {
                link_ = entry.value;
            }
            break;
        case Observed::write:
            if (entry.address == spec::reg(REG_FEAT_OFFER_LOW) ||
                entry.address == spec::reg(REG_FEAT_OFFER_HIGH)) {
                sampled();
                const std::uint32_t expected = entry.address == spec::reg(REG_FEAT_OFFER_LOW)
                                                   ? spec::kFeaturesLow
                                                   : spec::kFeaturesHigh;
                if (entry.value != expected) {
                    fail(entry, "HIF-01", "offered features", hex(expected), hex(entry.value));
                }
            } else if (entry.address == spec::reg(REG_FW_STATE) && entry.value == spec::kReady) {
                check_ready(entry, before);
            } else if (entry.address == spec::reg(REG_HOST_STATUS)) {
                check_status(entry);
            }
            break;
        case Observed::pass_end:
            check_link_pass(entry, before);
            break;
        default:
            break;
    }
}

void HostCheck::check_ready(const Observation& entry, const Timeline& before) {
    sampled();
    const auto low = before.device.value(spec::reg(REG_FEAT_OFFER_LOW), entry.time_ns);
    const auto high = before.device.value(spec::reg(REG_FEAT_OFFER_HIGH), entry.time_ns);
    if (low != spec::kFeaturesLow || high != spec::kFeaturesHigh) {
        fail(entry, "HIF-01", "features offered at FW_STATE 1",
             std::format("{} {}", hex(spec::kFeaturesLow), hex(spec::kFeaturesHigh)),
             std::format("{} {}", hex(low.value_or(0)), hex(high.value_or(0))));
    }
}

void HostCheck::check_status(const Observation& entry) {
    sampled();
    if (!link_ || entry.value != (*link_ & 1U)) {
        fail(entry, "LNK-01", "HOST_STATUS",
             link_ ? std::format("{}, the link state read last", *link_ & 1U)
                   : std::string{"after LINK_STATE was read"},
             hex(entry.value));
    }
}

void HostCheck::check_link_pass(const Observation& entry, const Timeline& before) {
    if (before.cpu.phase() != Phase::pass || before.cpu.served() != EVENT_LINK) {
        return;
    }
    sampled();
    const auto handler = before.cpu.after_clear();
    const auto status = before.device.value(spec::reg(REG_HOST_STATUS), entry.time_ns);
    const bool shown = std::ranges::any_of(handler, [&](const Access& access) {
        return !access.write && access.address == spec::reg(REG_LINK_STATE) &&
               (access.value & 1U) == status;
    });
    if (!shown && link_) {
        fail(entry, "LNK-01", "HOST_STATUS at the end of a LINK pass", std::to_string(*link_ & 1U),
             std::to_string(status.value_or(0)));
    }
}

}  // namespace nic::checks
