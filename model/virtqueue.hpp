#pragma once

#include <cstdint>

#include "interface/testbench.hpp"

namespace nic {

/// One virtqueue, with everything that changes in it.
struct VirtQueue {
    /// As the last set_ring gave it. A queue that never got a ring has size 0 and no chain.
    RingSetup ring;
};

}  // namespace nic
