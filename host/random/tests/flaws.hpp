#pragma once

#include <algorithm>
#include <array>
#include <optional>
#include <string_view>
#include <utility>

#include "host/checks/judged.hpp"
#include "host/random/operation.hpp"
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
    {"late_count", Flaw::late_count},
    {"stale_setting", Flaw::stale_setting},
    {"hasty_timer", Flaw::hasty_timer},
    {"silent_timer", Flaw::silent_timer},
    {"silent_halt", Flaw::silent_halt},
    {"restless_timer", Flaw::restless_timer},
    {"late_clear", Flaw::late_clear},
    {"cleared_table", Flaw::cleared_table},
    {"hurried_timer", Flaw::hurried_timer},
    {"endless_event", Flaw::endless_event},
    {"gap_in_record", Flaw::gap_in_record},
    {"crash", Flaw::crash},
    {"hang", Flaw::hang},
    {"address", Flaw::address},
});

[[nodiscard]] inline std::optional<Flaw> find_flaw(std::string_view name) {
    const auto* const found =
        std::ranges::find(kFlaws, name, &std::pair<std::string_view, Flaw>::first);
    return found == kFlaws.end() ? std::nullopt : std::optional{found->second};
}

/// Makes stand-ins with this flaw.
[[nodiscard]] inline checks::JudgedMachine::Make with(Flaw flaw, Scope scope = Scope::settings) {
    return [=](Profile profile, const PowerOn& options, Observer& observer, Scheduler& scheduler) {
        return make_stand_in(profile, options, observer, scheduler, flaw, scope);
    };
}

}  // namespace nic::random
