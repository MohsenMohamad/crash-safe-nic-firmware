#include "host/checks/host_check.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <string>

#include "host/checks/bank.hpp"
#include "host/checks/check.hpp"
#include "host/checks/pass_view.hpp"
#include "host/checks/spec.hpp"
#include "host/reference/settings.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"

namespace nic::checks {
namespace {

constexpr std::uint32_t kConfigEnd = 20;
/// `speed` and `duplex` are unknown. 40 bytes of key, 128 table entries, six hash types.
constexpr std::array<std::uint32_t, 3> kConfigRest = {0xFFFFFFFF, 0x008028FF, 0x0000003F};

}  // namespace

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
        case Observed::config_read:
            if (before.stage >= 2) {
                check_config(entry, before);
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

/// Six words at one instant. The address is the old or the new one of the command in the
/// slot, never a mixture, and that of the active bank.
void HostCheck::check_config(const Observation& entry, const Timeline& before) {
    sampled();
    const std::uint32_t follows = entry.address == 0 ? entry.address : config_.address + 4;
    if (entry.address != follows || entry.address > kConfigEnd ||
        (entry.address != 0 && entry.time_ns != config_.time_ns)) {
        fail(entry, "configuration space", "offset", std::to_string(follows),
             std::to_string(entry.address));
    }
    const std::uint32_t first = config_.value;
    config_ = entry;
    const std::uint32_t status = before.device.value(spec::reg(REG_HOST_STATUS), 0).value_or(0);
    const auto shows = [&](const reference::Address& mac) {
        const auto byte = [&](std::size_t i) { return std::uint32_t{mac.at(i)}; };
        const std::uint32_t low = byte(0) | (byte(1) << 8U) | (byte(2) << 16U) | (byte(3) << 24U);
        const std::uint32_t high = byte(4) | (byte(5) << 8U);
        return entry.address == 0 ? entry.value == low
                                  : first == low && (entry.value & 0xFFFFU) == high;
    };
    if (entry.address <= 4) {
        const Bank* bank = before.host.bank(before.device.generation());
        const bool legal = std::ranges::any_of(
            before.host.model().legal(),
            [&](const reference::Settings& settings) { return shows(settings.mac); });
        if (!legal || (bank != nullptr && !shows(bank->settings.mac))) {
            fail(entry, "CTL-14", std::format("configuration space at {}", entry.address),
                 "the address of the active settings, old or new", hex(entry.value));
        }
        if (entry.address == 4 && (entry.value >> 16U) != (status & 1U)) {
            fail(entry, "LNK-01", "status in the configuration space", std::to_string(status & 1U),
                 std::to_string(entry.value >> 16U));
        }
        return;
    }
    const std::uint32_t expected = entry.address == 8 ? before.device.numbers().pairs
                                                      : kConfigRest.at((entry.address - 12) / 4);
    if (entry.value != expected) {
        fail(entry, "configuration space", std::format("word at {}", entry.address), hex(expected),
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
