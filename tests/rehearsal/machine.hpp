#pragma once

#include <cstdint>
#include <memory>

#include "card.hpp"
#include "interface/observation.hpp"
#include "interface/testbench.hpp"

namespace rehearsal {

/// The stand-ins behind the interface of the real ones.
[[nodiscard]] std::unique_ptr<nic::Machine> make_machine(nic::Profile profile,
                                                         const nic::PowerOn& options,
                                                         nic::Observer& observer,
                                                         nic::Scheduler& scheduler,
                                                         const Habits& habits);
[[nodiscard]] std::unique_ptr<nic::Device> make_device(nic::Profile profile,
                                                       const nic::PowerOn& options,
                                                       nic::Observer& observer,
                                                       const Habits& habits);
[[nodiscard]] std::unique_ptr<nic::GuestClock> make_guest_clock(nic::Machine& machine,
                                                                std::uint64_t now_ns,
                                                                const Habits& habits);

}  // namespace rehearsal
