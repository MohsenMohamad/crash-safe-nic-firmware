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
    {"endless_event", Flaw::endless_event},
    {"gap_in_record", Flaw::gap_in_record},
    {"crash", Flaw::crash},
    {"hang", Flaw::hang},
    {"process_id", Flaw::process_id},
});

/// Makes stand-ins with this flaw.
[[nodiscard]] inline checks::JudgedMachine::Make with(Flaw flaw) {
    return
        [flaw](Profile profile, const PowerOn& options, Observer& observer, Scheduler& scheduler) {
            return make_stand_in(profile, options, observer, scheduler, flaw);
        };
}

}  // namespace nic::random
