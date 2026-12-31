#include <cstddef>
#include <iostream>
#include <span>

#include "host/random/command_line.hpp"
#include "host/random/real_card.hpp"
#include "interface/testbench.hpp"

namespace {

nic::random::MakeCapture make_capture() {
    if constexpr (nic::random::kHasCapture) {
        return nic::make_capture;
    }
    return nullptr;
}

}  // namespace

/// The random host for the real firmware on the device model.
int main(int argc, char** argv) {
    if (!nic::random::kCardIsThere) {
        std::cout << "NOT_RUN: the card is complete for stage " << nic::random::kCardStage
                  << " only\n";
        return 2;
    }
    const std::span words{argv, static_cast<std::size_t>(argc)};
    return nic::random::run_command_line(words.subspan(1),
                                         {.make = nic::make_machine,
                                          .start = {nic::random::kThisProgram},
                                          .scope = nic::random::kCardScope,
                                          .make_capture = make_capture(),
                                          .card_part = nic::random::kPartWithoutFirmware});
}
