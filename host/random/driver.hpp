#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "host/checks/spec.hpp"
#include "host/random/operation.hpp"
#include "interface/observation.hpp"
#include "interface/testbench.hpp"

/// The host side of docs/spec/host-interface.md, Rings: what a legal driver keeps in guest
/// memory. It believes the used ring and judges nothing.
namespace nic::random {

/// Each descriptor has a buffer of its own with this size.
inline constexpr std::uint32_t kBufferBytes = 2'048;
/// The longest chain that an operation may ask for.
inline constexpr std::size_t kMostPieces = 16;
inline constexpr std::uint32_t kLastCause = 7;

/// How long a ring can be here. The device allows any power of two up to the largest.
inline constexpr std::uint32_t kFewestEntries = 4;
inline constexpr std::uint32_t kMostEntries = 256;
[[nodiscard]] constexpr std::uint32_t most_entries(Profile profile) {
    return profile == Profile::small ? 8 : kMostEntries;
}

/// Whether the device has to accept these chains if nothing is damaged (RNG-10 to RNG-16).
[[nodiscard]] bool is_legal(const OfferChains& chains, const checks::spec::Numbers& numbers);

class Driver {
  public:
    Driver(const checks::spec::Numbers& numbers, const RingPlan& plan);

    /// Allocates rings, as behind a power-on or a reset of the device. The old ones stay as
    /// they were. Returns the new memory table, in which the addresses are the same.
    [[nodiscard]] std::vector<GuestRegion> new_rings();
    /// Prepares the empty rings of a queue.
    [[nodiscard]] RingSetup start(std::uint32_t queue);

    /// Returns whether at least one chain was offered.
    bool offer(const OfferChains& chains);
    void set_quiet(std::uint32_t queue, bool on);
    /// Makes the damaged chain the one that was meant. Only while the queue is at rest.
    void repair(std::uint32_t queue);
    /// The available index behind the last legal chain.
    [[nodiscard]] std::uint16_t offered(std::uint32_t queue) const {
        return queues_.at(queue).offered;
    }
    [[nodiscard]] bool is_damaged(std::uint32_t queue) const {
        return !queues_.at(queue).damage.empty();
    }

  private:
    /// A place in a region.
    struct Place {
        std::size_t region = 0;
        std::size_t offset = 0;
    };
    struct Undo {
        Place place;
        std::uint64_t value = 0;
        std::size_t size = 0;
    };
    struct Descriptor {
        std::uint64_t address = 0;
        std::uint32_t length = 0;
        std::uint16_t flags = 0;
        std::uint16_t next = 0;
    };
    struct Queue {
        std::uint16_t offered = 0;  ///< The available index.
        std::uint16_t used = 0;     ///< The first used element that nobody has read.
        std::vector<std::uint16_t> free;
        /// The descriptors of the chains that are out, by their head.
        std::vector<std::vector<std::uint16_t>> out;
        std::vector<Undo> damage;
    };

    [[nodiscard]] std::uint64_t load(Place place, std::size_t size) const;
    void store(Place place, std::uint64_t value, std::size_t size);
    /// Notes the old value, for `repair`.
    void spoil(std::uint32_t queue, Place place, std::uint64_t value, std::size_t size);

    [[nodiscard]] static Place rings_of(std::uint32_t queue, std::size_t offset);
    [[nodiscard]] Place buffer(std::uint32_t queue, std::uint16_t descriptor) const;
    [[nodiscard]] std::uint64_t buffer_address(std::uint32_t queue, std::uint16_t descriptor) const;
    [[nodiscard]] static Place descriptor(std::uint32_t queue, std::uint16_t index);
    [[nodiscard]] std::uint16_t slot(std::uint16_t index) const;

    void collect(std::uint32_t queue);
    void write(std::uint32_t queue, std::uint16_t index, const Descriptor& value);
    bool offer_one(const OfferChains& chains, std::uint32_t cause);
    void fill(std::uint32_t queue, const std::vector<std::uint16_t>& chain,
              const OfferChains& chains);
    void damage(const OfferChains& chains, const std::vector<std::uint16_t>& chain);
    void damage_next(const OfferChains& chains, const std::vector<std::uint16_t>& chain);
    void damage_buffer(const OfferChains& chains, const std::vector<std::uint16_t>& chain);
    void damage_sizes(const OfferChains& chains, const std::vector<std::uint16_t>& chain);

    checks::spec::Numbers numbers_;
    RingPlan plan_;
    /// The rings, and directly behind them in guest memory the buffers.
    std::array<std::vector<std::byte>, 2> memory_;
    /// What the device or the checks may still look at.
    std::vector<std::vector<std::byte>> old_rings_;
    std::vector<Queue> queues_;
};

/// The latency of every DMA operation. A decision belongs to the number of a chain and a
/// step, so it stays the same if an operation of the episode is removed.
class Latencies final : public DmaTiming {
  public:
    using Name = std::pair<std::uint64_t, DmaStep>;

    Latencies(Profile profile, std::uint32_t seed) : profile_{profile}, seed_{seed} {}

    void stick(const Name& name) { to_stick_.push_back(name); }
    /// From now on every operation ends.
    void stick_no_more() { to_stick_.clear(); }
    /// Follows the record.
    void observe(const Observation& entry);

    /// The operation that does not end by itself, also behind FORCE.
    [[nodiscard]] const std::optional<Name>& stuck() const { return stuck_; }
    [[nodiscard]] bool is_under_way(const Name& name) const;

    [[nodiscard]] std::uint64_t latency_ns(std::uint32_t queue, std::uint64_t chain,
                                           DmaStep step) noexcept override;

  private:
    Profile profile_;
    std::uint32_t seed_;
    std::vector<Name> to_stick_;
    std::optional<Name> stuck_;
    std::vector<Name> under_way_;
};

}  // namespace nic::random
