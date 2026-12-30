#pragma once

#include <array>
#include <string_view>
#include <utility>

#include "host/checks/judged.hpp"
#include "host/random/tests/stand_in.hpp"

namespace nic::random {

inline constexpr auto kFlaws = std::to_array<std::pair<std::string_view, Flaw>>({
    {"none", Flaw::none},
    {"ignored_vlan", Flaw::ignored_vlan},
    {"accepted_wrap", Flaw::accepted_wrap},
    {"sticky_overflow", Flaw::sticky_overflow},
    {"early_completion", Flaw::early_completion},
    {"shown_shadow", Flaw::shown_shadow},
    {"forgotten_command", Flaw::forgotten_command},
    {"short_length", Flaw::short_length},
    {"lost_doorbell", Flaw::lost_doorbell},
    {"unwrapped_index", Flaw::unwrapped_index},
    {"accepted_indirect", Flaw::accepted_indirect},
    {"fixed_latency", Flaw::fixed_latency},
    {"late_write", Flaw::late_write},
    {"lost_chains", Flaw::lost_chains},
    {"loud", Flaw::loud},
    {"silent_link", Flaw::silent_link},
    {"no_force", Flaw::no_force},
    {"forgotten_stop", Flaw::forgotten_stop},
    {"kept_settings", Flaw::kept_settings},
    {"endless_event", Flaw::endless_event},
    {"gap_in_record", Flaw::gap_in_record},
    {"crash", Flaw::crash},
    {"hang", Flaw::hang},
    {"address", Flaw::address},
});

/// Makes stand-ins with this flaw.
[[nodiscard]] inline checks::JudgedMachine::Make with(Flaw flaw, bool queues = false) {
    return [=](Profile profile, const PowerOn& options, Observer& observer, Scheduler& scheduler) {
        return make_stand_in(profile, options, observer, scheduler, flaw, queues);
    };
}

}  // namespace nic::random
