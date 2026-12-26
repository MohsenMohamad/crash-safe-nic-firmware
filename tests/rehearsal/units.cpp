#include <bit>
#include <cstdint>
#include <span>

#include "host/checks/spec.hpp"
#include "host/reference/command.hpp"
#include "interface/firmware_units.h"

// The units that the rows call, for the rehearsal.

uint32_t pending_select(uint32_t pending, uint32_t run, uint32_t rotated) {
    if (run % nic::checks::spec::rotating_every() != 0) {
        return static_cast<uint32_t>(std::countr_zero(pending));
    }
    std::uint32_t event = (rotated + 1) % 8;
    while ((pending >> event & 1U) == 0) {
        event = (event + 1) % 8;
    }
    return event;
}

bool hal_time_reached(uint32_t now, uint32_t deadline) { return now - deadline < 0x80000000U; }

uint32_t ctrl_validate(const uint8_t* command, uint32_t length, bool /*truncated*/,
                       uint64_t features, uint32_t pairs) {
    const nic::reference::Limits limits{.pairs = pairs, .unicast = 16, .multicast = 32};
    return nic::reference::judge(std::span{command, length}, features, limits).ok() ? 0 : 1;
}
