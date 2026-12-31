#include <algorithm>
#include <cstddef>
#include <iostream>
#include <span>
#include <string_view>
#include <utility>

#include "host/random/command_line.hpp"
#include "host/random/operation.hpp"
#include "host/random/tests/flaws.hpp"

/// `random_rehearsal FLAW run ...`: the random host with a stand-in that has this flaw.
/// `queues/FLAW` stands for a stand-in with queues, and `coalescing/FLAW` for one that also
/// has coalescing.
int main(int argc, char** argv) {
    using nic::random::kFlaws;
    const std::span words{argv, static_cast<std::size_t>(argc)};
    std::string_view name{words.size() < 2 ? "" : words[1]};
    using nic::random::Scope;
    Scope scope = Scope::settings;
    for (const auto& [prefix, wanted] : {std::pair{std::string_view{"queues/"}, Scope::queues},
                                         {std::string_view{"coalescing/"}, Scope::coalescing}}) {
        if (name.starts_with(prefix)) {
            name.remove_prefix(prefix.size());
            scope = wanted;
        }
    }
    const auto* const flaw =
        std::ranges::find(kFlaws, name, &std::pair<std::string_view, nic::random::Flaw>::first);
    if (flaw == kFlaws.end()) {
        std::cout << "The first word is `none` or a flaw of host/random/tests/flaws.hpp, "
                     "for a card with more behind `queues/` or `coalescing/`\n";
        return 2;
    }
    return nic::random::run_command_line(words.subspan(2),
                                         {.make = nic::random::with(flaw->second, scope),
                                          .start = {nic::random::kThisProgram, words[1]},
                                          .scope = scope});
}
