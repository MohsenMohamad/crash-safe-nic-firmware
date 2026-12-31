#pragma once

#include <cstdint>

#include "host/checks/spec.hpp"
#include "host/explore/path.hpp"
#include "interface/testbench.hpp"

/// The reduction inside a pass. If an access and an event do not depend on each other, both
/// orders give the same state, so the event need not be tried behind this access too: it has
/// been tried before it. Only docs/spec/device-interface.md decides this, not the firmware.
namespace nic::explore {

/// The sweep calls an operation stuck above this age (Q_AGE_US).
inline constexpr std::uint32_t kStuckUs = 20'000;

/// Whether no event can depend on an access.
[[nodiscard]] bool concerns_only_the_firmware(const Access& access);
/// Whether the order of an access and an event may matter. `raised` are the event bits that the
/// event sets, because it changes a register that the firmware reads (DEV-04). An access that
/// is not known here depends on everything.
[[nodiscard]] bool depend(const Access& access, const Event& event, std::uint32_t raised,
                          const checks::spec::Numbers& numbers);
/// The same for two events.
[[nodiscard]] bool depend(const Event& first, const Event& second);

}  // namespace nic::explore
