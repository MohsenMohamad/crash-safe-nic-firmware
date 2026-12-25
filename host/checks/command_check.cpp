#include "host/checks/command_check.hpp"

#include <cstdint>
#include <format>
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

void BankCheck::observe(const Observation& entry, const Timeline& before) {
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
