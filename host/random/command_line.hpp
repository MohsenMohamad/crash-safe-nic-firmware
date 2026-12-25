#pragma once

#include <iosfwd>
#include <span>
#include <string_view>

#include "host/checks/judged.hpp"

namespace nic::random {

/// The program of host/random/README.md for the cards that `make` makes. Returns its exit
/// code: 0 PASS, 1 FAIL, 2 ERROR.
[[nodiscard]] int run_command_line(std::span<const std::string_view> arguments,
                                   const checks::JudgedMachine::Make& make, std::ostream& out);

/// For `main`: the words of the command, and standard output.
[[nodiscard]] int run_command_line(std::span<char* const> words,
                                   const checks::JudgedMachine::Make& make) noexcept;

}  // namespace nic::random
