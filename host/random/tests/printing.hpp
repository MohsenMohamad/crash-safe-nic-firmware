#pragma once

#include <ostream>

#include "host/random/campaign.hpp"
#include "host/random/operation.hpp"
#include "host/random/player.hpp"
#include "host/random/replay.hpp"
#include "interface/testbench.hpp"

// For messages of GoogleTest. Without them it prints the bytes of an object, and the names
// of tests with parameters would hold addresses.

namespace nic {
inline void PrintTo(Profile profile, std::ostream* out) { *out << random::name(profile); }
}  // namespace nic

namespace nic::random {
inline void PrintTo(const Failure& failure, std::ostream* out) {
    *out << failure.check << " | " << failure.rule << " | " << failure.field;
}
inline void PrintTo(const SeedReport& report, std::ostream* out) { *out << to_text(report); }
inline void PrintTo(const Replay& replay, std::ostream* out) { *out << to_text(replay); }
}  // namespace nic::random
