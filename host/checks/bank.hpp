#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "host/checks/spec.hpp"
#include "host/reference/settings.hpp"
#include "interface/testbench.hpp"

namespace nic::checks {

/// The words of the active bank, by offset divided by 4. Unlisted ones are 0.
using BankWords = std::vector<std::uint32_t>;

[[nodiscard]] BankWords read_bank(const Stimulus& card, const spec::Numbers& numbers);

/// The settings that a bank holds. No command allows a bank with a problem.
struct Bank {
    struct Problem {
        std::string field;
        std::string expected;
        std::string actual;
    };
    reference::Settings settings;
    std::optional<Problem> problem;
};

/// Reads only what is a setting by docs/spec/device-interface.md.
[[nodiscard]] Bank decode(const BankWords& words, const reference::Limits& limits);

}  // namespace nic::checks
