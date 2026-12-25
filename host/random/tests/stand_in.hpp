#pragma once

#include <cstdint>
#include <memory>

#include "interface/observation.hpp"
#include "interface/testbench.hpp"

namespace nic::random {

/// What the stand-in does wrong.
enum class Flaw : std::uint8_t {
    none,
    // Found by a check.
    ignored_vlan,       ///< VLAN_ADD from 2,048 on returns OK and adds nothing.
    accepted_wrap,      ///< The length of MAC_TABLE_SET is compared modulo 2^32.
    sticky_overflow,    ///< Multicast overflow stays on after a later list that fits.
    early_completion,   ///< CC_DONE does not wait for the old generation.
    shown_shadow,       ///< The configuration space shows the open bank.
    forgotten_command,  ///< The sweep reads CC_SEQ and forgets a lost CTRL.
    // No verdict.
    endless_event,  ///< LINK is pending again after each service.
    gap_in_record,  ///< One entry of the record is missing.
    crash,          ///< The program ends at MAC_ADDR_SET.
    hang,           ///< MAC_ADDR_SET never returns.
    address,        ///< The record depends on the address layout of the process.
};

/// A small card with a firmware of its own, written from docs/spec, so that the random
/// host has something to drive before the real parts exist. It borrows the classifier and
/// the commands of the reference model, and so says nothing about them. No restart, no
/// watchdog, no queues.
[[nodiscard]] std::unique_ptr<Machine> make_stand_in(Profile profile, const PowerOn& options,
                                                     Observer& observer, Scheduler& scheduler,
                                                     Flaw flaw);

}  // namespace nic::random
