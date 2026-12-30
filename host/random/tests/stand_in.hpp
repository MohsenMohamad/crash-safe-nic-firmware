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
    // With queues, found by a check.
    short_length,       ///< The used length of a received frame leaves out the header.
    lost_doorbell,      ///< A doorbell does nothing.
    unwrapped_index,    ///< The available index is compared without its wrap.
    accepted_indirect,  ///< A chain with INDIRECT is fetched, not by the control queue.
    fixed_latency,      ///< Every DMA operation takes 1 us.
    late_write,         ///< An operation that ends after FORCE writes the used index.
    lost_chains,        ///< RESUME does not begin with the oldest discarded chain.
    loud,               ///< Notifies whatever avail.flags says.
    silent_link,        ///< No notification for a link change during a reset.
    no_force,           ///< A queue in ABORTING gets no FORCE.
    forgotten_stop,     ///< A queue in RUN gets no STOP.
    kept_settings,      ///< A reset leaves the settings as they are.
    // No verdict.
    endless_event,  ///< LINK is pending again after each service.
    gap_in_record,  ///< One entry of the record is missing.
    crash,          ///< The program ends at MAC_ADDR_SET.
    hang,           ///< MAC_ADDR_SET never returns.
    address,        ///< The record depends on the address layout of the process.
};

/// A small card with a firmware of its own, written from docs/spec, so that the random
/// host has something to drive before the real parts exist. It borrows the classifier, the
/// commands and the validation of a ring from the reference model, and so says nothing about
/// them. No restart and no watchdog. Without `queues` it is a card of stage 2, otherwise one
/// of part 2 of stage 3.
[[nodiscard]] std::unique_ptr<Machine> make_stand_in(Profile profile, const PowerOn& options,
                                                     Observer& observer, Scheduler& scheduler,
                                                     Flaw flaw, bool queues = false);

}  // namespace nic::random
