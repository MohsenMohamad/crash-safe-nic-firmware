#pragma once

#include <cstdint>

#include "host/random/operation.hpp"
#include "host/random/player.hpp"

namespace nic::random {

struct Shrunk {
    Episode episode;
    Played played;           ///< The run of this episode. It fails like the original.
    std::uint64_t runs = 0;  ///< How many episodes were tried.
};

/// Makes a failing episode smaller: cuts its end, then removes operations, decisions of the
/// schedule and values. A step stays only if the first failure keeps its signature. `runs`
/// limits the work. What is left then is still a failing episode.
[[nodiscard]] Shrunk shrink(const Card& card, const Episode& episode, const Played& played,
                            std::uint64_t runs);

}  // namespace nic::random
