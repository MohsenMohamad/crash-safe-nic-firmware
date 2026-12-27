#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "host/checks/spec.hpp"
#include "host/reference/ring.hpp"
#include "interface/testbench.hpp"

/// What host, link and hardware can bring about at all, by docs/spec. A record that
/// holds anything else shows a mistake of the test or of the device model, and no
/// firmware can be judged by it.
namespace nic::checks {

/// The smallest and the largest number of bytes in a slot.
struct SlotLimits {
    std::uint32_t smallest = 0;
    std::uint32_t largest = 0;
    [[nodiscard]] constexpr bool allow(std::uint32_t bytes) const {
        return bytes >= smallest && bytes <= largest;
    }
};

/// Class and command (RNG-16), up to the command window.
inline constexpr SlotLimits kCommandBytes{.smallest = 2, .largest = 4096};
/// A header, up to the largest message.
inline constexpr SlotLimits kRequestBytes{.smallest = 20, .largest = 256};
/// Lower rates are unsupported.
inline constexpr std::uint32_t kLowestRateKbit = 1'000'000;

/// The largest frame that a test may send. The largest that a queue gets is 1,518.
inline constexpr std::size_t kLargestFrame = 65'535;
/// The longest DMA latency of the profile (docs/spec/behavior.md, Parameters).
[[nodiscard]] constexpr std::uint64_t longest_dma_ns(Profile profile) {
    return profile == Profile::small ? 4'000 : 200'000;
}

/// Whether a driver may negotiate these features and start the queues (HIF-01, HIF-03).
[[nodiscard]] bool may_negotiate(std::uint64_t features);

/// What a call may not do.
struct Refusal {
    std::string_view limit;
    std::string actual;
};
/// Regions that do not overlap and do not pass the end of the address space.
[[nodiscard]] std::optional<Refusal> refuse_memory(std::span<const GuestRegion> regions);
/// The rings of a queue in this memory (docs/verification/stage-3.md, Limits).
[[nodiscard]] std::optional<Refusal> refuse_ring(const RingSetup& ring,
                                                 const reference::Memory& memory, Profile profile);

/// CC_STATE and MB_STATE of a full slot that holds this number of bytes.
[[nodiscard]] constexpr std::uint32_t full_slot(std::uint32_t bytes) { return (bytes << 16U) | 1U; }

/// The values that this register can take, if `value` is none of them. `offset`
/// counts from the first register.
[[nodiscard]] std::optional<std::string_view> possible_instead(std::uint32_t offset,
                                                               std::uint32_t value,
                                                               const spec::Numbers& numbers);

}  // namespace nic::checks
