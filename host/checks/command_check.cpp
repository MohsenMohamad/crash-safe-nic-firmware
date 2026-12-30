#include "host/checks/command_check.hpp"

#include <algorithm>
#include <cstdint>
#include <format>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>

#include "host/checks/bank.hpp"
#include "host/checks/check.hpp"
#include "host/checks/device_view.hpp"
#include "host/checks/pass_view.hpp"
#include "host/checks/spec.hpp"
#include "host/reference/settings.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/settings.h"

namespace nic::checks {

void AckCheck::reject(const Observation& entry, std::string_view rule, std::string_view field,
                      std::string expected, std::string actual) {
    rejected_ = entry.number;
    fail(entry, rule, field, std::move(expected), std::move(actual));
}

bool AckCheck::rejected(const Observation& entry) const { return rejected_ == entry.number; }

void AckCheck::observe(const Observation& entry, const Timeline& before) {
    if (entry.kind != Observed::write || entry.address != spec::reg(REG_CC_DONE)) {
        return;
    }
    sampled();
    const DeviceView& device = before.device;
    if (!device.slot_is_full()) {
        reject(entry, "CCX-03", "CC_DONE", "a command in the slot", "an empty slot");
        return;
    }
    const std::uint32_t number =
        device.value(spec::reg(REG_CC_SEQ), entry.time_ns).value_or(0) & 0xFFFFU;
    if ((entry.value & 0xFFFFU) != number) {
        reject(entry, "CCX-03", "number in CC_DONE", hex(number), hex(entry.value & 0xFFFFU));
        return;
    }
    const auto& pending = before.host.model().pending();
    if (!pending) {
        // CHK-HARNESS reports it.
        rejected_ = entry.number;
        return;
    }
    const auto& verdict = pending->verdict;
    const std::uint32_t expected = number | (verdict.status() << 16U);
    if ((entry.value & 0x00FFFFFFU) != expected) {
        reject(entry, verdict.rule, std::format("CC_DONE for {}", name(verdict.kind)),
               hex(expected), hex(entry.value));
        return;
    }
    if (!verdict.ok()) {
        return;
    }
    if (before.command.commits() == 0) {
        reject(entry, "CTL-02", "CC_DONE with OK", "after a COMMIT", "before it");
    } else if (!device.table_is_idle()) {
        reject(entry, "CCX-06", "TBL_OLDEST at CC_DONE with OK", hex(device.generation()),
               hex(device.value(spec::reg(REG_TBL_OLDEST), entry.time_ns).value_or(0)));
    }
}

/// HRS-01 and RST-03.
void BankCheck::check_reset(const Observation& entry, const Timeline& before) {
    const DeviceView& device = before.device;
    const bool request = entry.kind == Observed::level &&
                         entry.address == spec::reg(REG_HOST_STATE) &&
                         (entry.value & spec::kResetRequest) != 0;
    if (request || entry.kind == Observed::cpu_start) {
        resets_ = 0;
        defaults_ = false;
        return;
    }
    if (entry.kind != Observed::write) {
        return;
    }
    if (device.commits(entry) && defaults_ && device.reset_requested()) {
        ++resets_;
        if (resets_ > 1) {
            fail(entry, "HRS-01", "commits of the defaults", "one for each request and CPU start",
                 std::to_string(resets_));
        }
    }
    if (entry.address == spec::reg(REG_TBL_CTL)) {
        constexpr std::uint32_t kDefaults = 3;
        defaults_ = entry.value == kDefaults;
        const auto running = [&](std::uint32_t queue) {
            return device.value(spec::queue_reg(queue, REG_Q_STATE), entry.time_ns)
                       .value_or(spec::kDisabled) != spec::kDisabled;
        };
        const auto queues = std::views::iota(0U, device.numbers().queues());
        if (defaults_ && before.part >= 2 && device.reset_requested() &&
            std::ranges::any_of(queues, running)) {
            fail(entry, "HRS-01", "DEFAULTS", "behind the RELEASE of the last queue",
                 std::format("with queue {} in use", *std::ranges::find_if(queues, running)));
        }
    }
    if (!device.completes_reset(entry)) {
        return;
    }
    sampled();
    if (resets_ == 0 || !device.table_is_idle()) {
        fail(entry, "HRS-01", "RESET_DONE",
             "behind the commit of the defaults, when TBL_OLDEST equals TBL_GEN",
             resets_ == 0 ? "without the commit" : "while a frame holds older settings");
        return;
    }
    const Bank* bank = before.host.bank(device.generation());
    if (bank == nullptr) {
        return;
    }
    auto expected = before.host.model();
    expected.reset();
    if (bank->problem) {
        fail(entry, "RST-03", bank->problem->field, bank->problem->expected, bank->problem->actual);
    } else if (const auto different = first_difference(expected.settings(), bank->settings)) {
        fail(entry, "RST-03", different->field, different->expected, different->actual);
    }
}

void BankCheck::observe(const Observation& entry, const Timeline& before) {
    if (entry.kind != Observed::write && entry.kind != Observed::level &&
        entry.kind != Observed::cpu_start) {
        return;
    }
    if (before.part >= 1) {
        check_reset(entry, before);
    }
    const auto& pending = before.host.model().pending();
    if (!before.device.completes_command(entry) || ack_->rejected(entry) || !pending) {
        return;
    }
    const Bank* bank = before.host.bank(before.device.generation());
    if (bank == nullptr) {
        return;
    }
    sampled();
    const std::string_view rule = pending->verdict.ok() ? pending->verdict.rule : "CTL-01";
    if (bank->problem) {
        fail(entry, rule, bank->problem->field, bank->problem->expected, bank->problem->actual);
        return;
    }
    if (const auto different = first_difference(pending->after, bank->settings)) {
        fail(entry, rule, different->field, different->expected, different->actual);
        return;
    }
    const std::uint32_t expected = pending->verdict.ok() ? 1 : 0;
    if (before.command.commits() != expected) {
        fail(entry, rule, "rise of TBL_GEN in the execution", std::to_string(expected),
             std::to_string(before.command.commits()));
    }
}

void WindowCheck::observe(const Observation& entry, const Timeline& /*before*/) {
    switch (entry.kind) {
        case Observed::cpu_start:
            read_.clear();
            break;
        case Observed::level:
            if (entry.address == spec::reg(REG_CC_SEQ)) {
                read_.clear();
            }
            break;
        case Observed::read:
            if (entry.address >= COMMAND_BASE && entry.address - COMMAND_BASE < COMMAND_SIZE) {
                sampled();
                if (!read_.insert(entry.address).second) {
                    fail(entry, "CCX-01", std::format("reads of {}", hex(entry.address)),
                         "one per execution", "a second one");
                }
            }
            break;
        default:
            break;
    }
}

}  // namespace nic::checks
