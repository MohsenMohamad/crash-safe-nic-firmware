#include "host/explore/plan.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace nic::explore {
namespace {

void put(std::vector<std::uint8_t>& bytes, std::uint32_t value, std::size_t size) {
    for (std::size_t i = 0; i < size; ++i) {
        bytes.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
    }
}

/// COAL_RX_SET. The timer never ends by itself in a path.
HostChange collect(std::uint32_t packets, std::uint32_t usecs) {
    HostChange change{
        .name = "COAL_RX_SET " + std::to_string(packets) + " " + std::to_string(usecs),
        .command = {6, 1}};
    put(change.command, packets, 4);
    put(change.command, usecs, 4);
    return change;
}

/// Above the largest identifier, so the answer is ERR.
HostChange refused() { return {.name = "VLAN_ADD 4096", .command = {2, 0, 0x00, 0x10}}; }

/// RSS_CONFIG without a hash type: every frame goes to this RX queue.
HostChange receive_in_pair(std::uint32_t pair) {
    constexpr std::size_t kKey = 40;
    HostChange change{.name = "RSS_CONFIG to pair " + std::to_string(pair), .command = {4, 1}};
    put(change.command, 0, 4);
    put(change.command, 0, 2);
    put(change.command, pair, 2);
    put(change.command, pair, 2);
    put(change.command, 1, 2);
    put(change.command, kKey, 1);
    change.command.resize(change.command.size() + kKey);
    return change;
}

HostChange of_the_card(HostChange::Kind kind) {
    return {
        .name = kind == HostChange::Kind::reset ? "reset" : "start", .kind = kind, .command = {}};
}

HostChange of_queue(HostChange::Kind kind, std::uint8_t queue) {
    return {.name = (kind == HostChange::Kind::stop ? "stop " : "enable ") + std::to_string(queue),
            .kind = kind,
            .command = {},
            .queue = queue};
}

constexpr std::uint32_t kLongUs = 0xFFFFFFFF;

std::vector<Plan> all_plans() {
    using Change = HostChange::Kind;
    const std::vector<HostChange> commands = {collect(2, kLongUs), collect(0, 0), refused()};
    const std::vector<HostChange> again = {of_the_card(Change::reset), of_the_card(Change::start)};
    const std::vector<HostChange> receiving = {of_queue(Change::stop, 0),
                                               of_queue(Change::enable, 0)};
    const std::vector<HostChange> sending = {of_queue(Change::stop, 1),
                                             of_queue(Change::enable, 1)};
    std::vector<HostChange> both = receiving;
    both.append_range(sending);
    std::vector<HostChange> collected = {collect(2, kLongUs)};
    collected.append_range(again);
    std::vector<HostChange> every = both;
    every.append_range(collected);
    std::vector<HostChange> with_command = receiving;
    with_command.append_range(collected);
    return {
        {.name = "E1", .queues = {0}, .prefix = {}, .changes = commands},
        {.name = "E1-second", .queues = {2}, .prefix = {receive_in_pair(1)}, .changes = commands},
        {.name = "E1-lost",
         .queues = {0},
         .prefix = {},
         .changes = commands,
         .most_changes = 2,
         .most_losses = 1},

        {.name = "E2-command", .queues = {0}, .prefix = {}, .changes = collected},
        {.name = "E2-received",
         .queues = {0, 1},
         .prefix = {},
         .changes = again,
         .most_changes = 2,
         .most_sent = 1},
        {.name = "E2-sent",
         .queues = {0, 1},
         .prefix = {},
         .changes = again,
         .most_changes = 2,
         .most_received = 1},

        {.name = "E3",
         .queues = {0, 1},
         .prefix = {},
         .changes = both,
         .most_received = 1,
         .most_sent = 1},
        {.name = "E3-received",
         .queues = {0, 1},
         .prefix = {},
         .changes = both,
         .most_changes = 2,
         .most_sent = 1},
        {.name = "E3-sent",
         .queues = {0, 1},
         .prefix = {},
         .changes = both,
         .most_changes = 2,
         .most_received = 1},
        // Every two host changes together, which the runs above have only in part.
        {.name = "E3-pairs",
         .queues = {0, 1},
         .prefix = {},
         .changes = every,
         .most_changes = 2,
         .most_received = 1,
         .most_sent = 1},
        {.name = "E3-command",
         .queues = {0},
         .prefix = {},
         .changes = with_command,
         .most_changes = 2},
        {.name = "E3-received-stuck",
         .queues = {0},
         .prefix = {},
         .changes = receiving,
         .most_ages = 1},
        {.name = "E3-sent-stuck",
         .queues = {0, 1},
         .prefix = {},
         .changes = sending,
         .most_ages = 1,
         .most_received = 0},
    };
}

}  // namespace

const std::vector<Plan>& plans() {
    static const std::vector<Plan> all = all_plans();
    return all;
}

const Plan* find_plan(std::string_view name) {
    const auto found = std::ranges::find(plans(), name, &Plan::name);
    return found == plans().end() ? nullptr : &*found;
}

}  // namespace nic::explore
