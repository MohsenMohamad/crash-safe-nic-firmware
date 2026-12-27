#include "adapter/guest_clock.hpp"

#include <algorithm>
#include <cstdint>
#include <memory>

#include "interface/testbench.hpp"

namespace nic {

SteppedClock::SteppedClock(Machine& machine, std::uint64_t now_ns)
    : machine_{&machine}, base_ns_{now_ns}, virtual_base_ns_{machine.now_ns()} {}

std::uint64_t SteppedClock::virtual_ns(std::uint64_t now_ns) const {
    return virtual_base_ns_ + (std::max(now_ns, base_ns_) - base_ns_);
}

bool SteppedClock::is_behind(std::uint64_t now_ns) const {
    return machine_->now_ns() < virtual_ns(now_ns);
}

std::uint64_t SteppedClock::cut_lag(std::uint64_t now_ns) {
    const std::uint64_t target = virtual_ns(now_ns);
    const std::uint64_t reached = machine_->now_ns();
    if (target <= reached || target - reached <= LONGEST_LAG_NS) {
        return 0;
    }
    const std::uint64_t cut = target - reached - LONGEST_LAG_NS;
    base_ns_ = now_ns;
    virtual_base_ns_ = target - cut;
    return cut;
}

void SteppedClock::step(std::uint64_t now_ns) {
    const std::uint64_t target = virtual_ns(now_ns);
    const std::uint64_t reached = machine_->now_ns();
    if (reached < target) {
        machine_->run_until(std::min(target, reached + LONGEST_STEP_NS));
    }
    // run_until() leaves what is due at its end. Without this a caller that wakes up exactly
    // in time would find nothing done, and would have to wake up again.
    if (machine_->now_ns() == target && machine_->next_due_ns() == target) {
        machine_->run_until(target + 1);
    }
}

std::uint64_t SteppedClock::follow(std::uint64_t now_ns) {
    const std::uint64_t cut = cut_lag(now_ns);
    step(now_ns);
    while (is_behind(now_ns)) {
        step(now_ns);
    }
    return cut;
}

std::uint64_t SteppedClock::wake_ns() const {
    return base_ns_ + (machine_->next_due_ns() - virtual_base_ns_);
}

std::unique_ptr<GuestClock> make_guest_clock(Machine& machine, std::uint64_t now_ns) {
    return std::make_unique<SteppedClock>(machine, now_ns);
}

}  // namespace nic
