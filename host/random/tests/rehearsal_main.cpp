#include <algorithm>
#include <cstddef>
#include <iostream>
#include <span>
#include <string_view>
#include <utility>

#include "host/random/command_line.hpp"
#include "host/random/tests/flaws.hpp"

/// `random_rehearsal FLAW run ...`: the random host with a stand-in that has this flaw.
int main(int argc, char** argv) {
    using nic::random::kFlaws;
    const std::span words{argv, static_cast<std::size_t>(argc)};
    const auto* const flaw =
        std::ranges::find(kFlaws, std::string_view{words.size() < 2 ? "" : words[1]},
                          &std::pair<std::string_view, nic::random::Flaw>::first);
    if (flaw == kFlaws.end()) {
        std::cout << "The first word is `none` or a flaw of host/random/tests/flaws.hpp\n";
        return 2;
    }
    return nic::random::run_command_line(
        words.subspan(2),
        {.make = nic::random::with(flaw->second), .start = {nic::random::kThisProgram, words[1]}});
}
