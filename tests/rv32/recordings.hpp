#pragma once

#include <cstdint>
#include <functional>
#include <ostream>
#include <string>
#include <vector>

#include "host/checks/judged.hpp"

/// The runs of the native build that the RV32 image has to repeat.
namespace rv32 {

/// One life of the card, from its power-on to the end of the record.
struct Recording {
    std::string name;
    /// Runs it on a card from `make`. Returns what a check found first, or nothing. A run
    /// that breaks a rule is no example for the image, but its passes still have a cost.
    std::function<std::string(const nic::checks::JudgedMachine::Make& make)> run;
    friend void PrintTo(const Recording& each, std::ostream* out) { *out << each.name; }
};

/// Always the same ones, in the same order. Together they reach every handler and every
/// command of the firmware. The job `rv32` checks that in the records. `part` is the lowest
/// part of stage 3 that firmware and card have, 0 for none, and `card_part` that of the card
/// alone, 0 for the same.
[[nodiscard]] std::vector<Recording> recordings(std::uint32_t part, std::uint32_t card_part = 0);

}  // namespace rv32
