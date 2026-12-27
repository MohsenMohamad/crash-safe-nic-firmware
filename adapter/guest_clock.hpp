#pragma once

#include <cstdint>

#include "interface/testbench.hpp"

namespace nic {

/// The guest clock of BEH-05 with its steps, so that the messages and doorbells of the guest
/// can be served between two of them.
class SteppedClock final : public GuestClock {
  public:
    static constexpr std::uint64_t LONGEST_STEP_NS = 1'000'000;
    static constexpr std::uint64_t LONGEST_LAG_NS = 100'000'000;

    /// `now_ns` belongs to the present time of the machine, which must outlive the clock.
    SteppedClock(Machine& machine, std::uint64_t now_ns);

    std::uint64_t follow(std::uint64_t now_ns) override;
    [[nodiscard]] std::uint64_t wake_ns() const override;

    /// Cuts the lag behind `now_ns` to the longest one and returns how much that was.
    std::uint64_t cut_lag(std::uint64_t now_ns);
    /// One step towards `now_ns`. The last one also applies what is due exactly then.
    void step(std::uint64_t now_ns);
    [[nodiscard]] bool is_behind(std::uint64_t now_ns) const;

  private:
    /// The virtual time that belongs to a monotonic one.
    [[nodiscard]] std::uint64_t virtual_ns(std::uint64_t now_ns) const;

    Machine* machine_;
    // The two times at one moment.
    std::uint64_t base_ns_;
    std::uint64_t virtual_base_ns_;
};

}  // namespace nic
