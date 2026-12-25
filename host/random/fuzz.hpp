#pragma once

#include <cstdint>
#include <span>

#include "host/checks/judged.hpp"
#include "host/random/operation.hpp"
#include "interface/testbench.hpp"

/// Sequences of control commands for libFuzzer, judged by the same checks.
namespace nic::random {

struct FuzzCase {
    Profile profile = Profile::primary;
    Episode episode;
};
/// Any bytes give a legal sequence of calls. The commands in it are legal or not.
[[nodiscard]] FuzzCase fuzz_case(std::span<const std::uint8_t> data);

/// Runs the sequence. Prints a replay file and ends the program unless every check passed.
void fuzz(const checks::JudgedMachine::Make& make, std::span<const std::uint8_t> data);

}  // namespace nic::random
