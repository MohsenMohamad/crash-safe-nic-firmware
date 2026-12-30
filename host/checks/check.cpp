#include "host/checks/check.hpp"

#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <utility>

#include "host/checks/spec.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"

namespace nic::checks {

std::string_view name(CheckId check) {
    switch (check) {
        case CheckId::harness:
            return "CHK-HARNESS";
        case CheckId::registers:
            return "CHK-REG";
        case CheckId::loop:
            return "CHK-LOOP";
        case CheckId::time:
            return "CHK-TIME";
        case CheckId::trace:
            return "CHK-TRACE";
        case CheckId::host:
            return "CHK-HOST";
        case CheckId::restart:
            return "CHK-RESTART";
        case CheckId::acknowledge:
            return "CHK-ACK";
        case CheckId::bank:
            return "CHK-BANK";
        case CheckId::window:
            return "CHK-WINDOW";
        case CheckId::classifier:
            return "CHK-CLASS";
        case CheckId::ring:
            return "CHK-RING";
        case CheckId::chain:
            return "CHK-CHAIN";
        case CheckId::dma:
            return "CHK-DMA";
        case CheckId::count:
            return "CHK-COUNT";
        case CheckId::notify:
            return "CHK-NOTIFY";
        case CheckId::queue:
            return "CHK-QUEUE";
        case CheckId::rate:
            return "CHK-RATE";
        case CheckId::drain:
            return "CHK-DRAIN";
    }
    std::unreachable();
}

std::string to_string(const Violation& violation) {
    return std::format("CHECK {} | {} | entry {} at {} ns | {} | expected {} | actual {}",
                       name(violation.check), violation.rule, violation.entry, violation.time_ns,
                       violation.field, violation.expected, violation.actual);
}

std::string hex(std::uint32_t value) { return std::format("{:#010x}", value); }

std::string event_names(std::uint32_t events) {
    std::string names;
    for (std::uint32_t event = 0; event < EVENT_COUNT; ++event) {
        if ((events & spec::bit(event)) != 0) {
            names += names.empty() ? "" : ", ";
            names += spec::kEventNames.at(event);
        }
    }
    return names.empty() ? "none" : names;
}

void Check::fail(const Observation& entry, std::string_view rule, std::string_view field,
                 std::string expected, std::string actual) {
    if (!judging_ || violation_) {
        return;
    }
    violation_ = Violation{.check = id_,
                           .rule = rule,
                           .entry = entry.number,
                           .time_ns = entry.time_ns,
                           .field = std::string{field},
                           .expected = std::move(expected),
                           .actual = std::move(actual)};
}

}  // namespace nic::checks
