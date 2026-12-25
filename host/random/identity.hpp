#pragma once

#include "host/random/replay.hpp"

namespace nic::random {

/// The commit of the source and the build ID of the running program.
[[nodiscard]] Identity this_program();

}  // namespace nic::random
