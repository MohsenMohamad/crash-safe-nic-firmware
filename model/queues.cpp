// The virtqueues of the device: what the host gives them.

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "adapter/memory_table.hpp"
#include "adapter/split_ring.hpp"
#include "interface/testbench.hpp"
#include "model/hardware.hpp"

namespace nic {

void Hardware::set_memory(std::span<const GuestRegion> regions) {
    std::vector<MappedRegion> mapped;
    for (const GuestRegion& region : regions) {
        if (region.bytes.size() > std::numeric_limits<std::uint64_t>::max() - region.address) {
            fault();
            return;
        }
        mapped.push_back(
            {.guest_address = region.address,
             .bytes = {// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): bytes too.
                       reinterpret_cast<std::uint8_t*>(region.bytes.data()), region.bytes.size()}});
    }
    state_.memory = MemoryTable{std::move(mapped)};
}

void Hardware::set_ring(std::uint32_t queue, const RingSetup& ring) {
    if (queue >= fixed_.queue_count || host_enabled(queue) || !std::has_single_bit(ring.size) ||
        ring.size > fixed_.ring_entries || !find_ring(ring, state_.memory)) {
        fault();
        return;
    }
    state_.queues.at(queue).ring = ring;
}

void Hardware::ring_doorbell(std::uint32_t queue) const {
    if (queue >= fixed_.queue_count) {
        fault();
    }
}

/// VHU-04.
std::uint16_t Hardware::next_fetch(std::uint32_t queue) const {
    if (queue >= fixed_.queue_count) {
        fault();
        return 0;
    }
    return state_.queues.at(queue).ring.base;
}

/// 0 for an offset that cannot be read, because this call leaves no entry.
std::uint32_t Hardware::peek(std::uint32_t offset) const {
    return offset % sizeof(std::uint32_t) == 0 ? load_register(offset).value_or(0) : 0;
}

}  // namespace nic
