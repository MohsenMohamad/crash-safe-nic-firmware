#pragma once

#include <cstdint>
#include <memory>

#include "host/random/operation.hpp"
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
    // With coalescing, found by a check.
    late_count,      ///< Notifies one chain too late.
    stale_setting,   ///< A COMMIT does not touch the chains that wait for a notification.
    hasty_timer,     ///< The time comes before a chain that is used at the same moment.
    silent_timer,    ///< The time of a notification never comes.
    silent_halt,     ///< No notification at HALTED.
    restless_timer,  ///< The timer also notifies in STOPPING.
    // For the explorer: each one shows only if an event comes between two certain accesses.
    late_clear,     ///< CTRL is cleared behind the read of the slot, and no sweep sees that.
    cleared_table,  ///< TABLE is cleared when a command begins to wait. No sweep sees that either.
    hurried_timer,  ///< TIMER_CMP is much earlier than any deadline.
    // No verdict.
    endless_event,  ///< LINK is pending again after each service.
    gap_in_record,  ///< One entry of the record is missing.
    crash,          ///< The program ends at MAC_ADDR_SET.
    hang,           ///< MAC_ADDR_SET never returns.
    address,        ///< The record depends on the address layout of the process.
};

struct FirmwareMemory;

class StandInMachine : public Machine {
  public:
    [[nodiscard]] virtual FirmwareMemory& memory() = 0;
};

/// A small card with a firmware of its own, written from docs/spec, so that the random
/// host has something to drive before the real parts exist. It borrows the classifier, the
/// commands and the validation of a ring from the reference model, and so says nothing about
/// them. No restart and no watchdog.
[[nodiscard]] std::unique_ptr<StandInMachine> make_stand_in(Profile profile, const PowerOn& options,
                                                            Observer& observer,
                                                            Scheduler& scheduler, Flaw flaw,
                                                            Scope scope = Scope::settings);

}  // namespace nic::random
