#pragma once

#include <cstdint>
#include <type_traits>
#include <vector>

#include "host/checks/spec.hpp"
#include "host/random/tests/stand_in_reconciler.hpp"
#include "interface/firmware_port.h"
#include "interface/registers.h"

namespace nic::random {

/// Everything that the firmware half of the stand-in keeps between two passes, without a
/// padding byte. An unused word holds 0, and another one tells that it is unused.
struct FirmwareMemory {
    /// The step of the execution at which a command waits for the tables.
    // NOLINTNEXTLINE(performance-enum-size): a smaller one would need padding behind it
    enum class Step : std::uint32_t { none, begin, complete };

    std::uint32_t software = checks::spec::kAllEvents;
    std::uint32_t runs = 0;
    std::uint32_t rotated = EVENT_LINK;
    std::uint32_t time_us = 0;
    std::uint32_t next_sweep_us = 0;
    std::uint32_t last_sweep_us = 0;
    std::uint32_t sweep_requested = 0;
    std::uint32_t records = 0;

    // The levels of the last service.
    std::uint32_t host_state = 0;
    std::uint32_t slot = 0;
    std::uint32_t number = 0;
    std::uint32_t table_idle = 1;
    std::uint32_t mailbox = 0;
    std::uint32_t link_state = 0;
    std::uint32_t link_rate = 0;

    Step waits = Step::none;
    std::uint32_t waiting_number = 0;

    ReconcilerMemory reconciler;
};
static_assert(std::has_unique_object_representations_v<FirmwareMemory>);

/// What firmware_varying_words() would return for it.
[[nodiscard]] std::vector<firmware_word> varying_words();

}  // namespace nic::random
