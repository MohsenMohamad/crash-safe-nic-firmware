#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>

#include "host/random/fuzz.hpp"
#include "host/random/real_card.hpp"
#include "interface/testbench.hpp"

// The two functions that libFuzzer looks for.
extern "C" int LLVMFuzzerInitialize(int* argc, char*** argv);
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size);

int LLVMFuzzerInitialize(int* /*argc*/, char*** /*argv*/) {
    if (!nic::random::kCardIsThere) {
        std::cout << "NOT_RUN: the card is complete for stage " << nic::random::kCardStage
                  << " only\n"
                  << std::flush;
        // libFuzzer ignores what this function returns.
        std::_Exit(2);
    }
    return 0;
}

int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    nic::random::fuzz(nic::make_machine, {data, size});
    return 0;
}
