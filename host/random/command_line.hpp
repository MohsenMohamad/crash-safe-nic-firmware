#pragma once

#include <cstdint>
#include <iosfwd>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "host/checks/judged.hpp"
#include "host/random/operation.hpp"
#include "host/random/wire_tap.hpp"

namespace nic::random {

/// A program for one kind of card.
struct Program {
    checks::JudgedMachine::Make make;
    /// Starts a program for the same cards: a path, and words that go before the command.
    std::vector<std::string> start;
    Scope scope = Scope::settings;  ///< Of these cards.
    /// Without it, `--capture` is refused.
    MakeCapture make_capture = nullptr;
    /// The part of stage 3 that their device model alone has, 0 for the same.
    std::uint32_t card_part = 0;
};
/// The path of the program that runs.
inline constexpr const char* kThisProgram = "/proc/self/exe";

/// The program of host/random/README.md. Returns its exit code: 0 PASS, 1 FAIL, 2 ERROR.
[[nodiscard]] int run_command_line(std::span<const std::string_view> arguments,
                                   const Program& program, std::ostream& out);

/// For `main`: the words of the command, and standard output.
[[nodiscard]] int run_command_line(std::span<char* const> words, const Program& program) noexcept;

}  // namespace nic::random
