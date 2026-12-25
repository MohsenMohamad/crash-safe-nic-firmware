#include "host/checks/coverage.hpp"

#include <array>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "host/checks/device_view.hpp"
#include "host/checks/limits.hpp"
#include "host/checks/pass_view.hpp"
#include "host/reference/command.hpp"
#include "interface/observation.hpp"

namespace nic::checks {
namespace {

using reference::Fault;
using reference::Kind;

constexpr std::string_view kAccepted = "accepted commands";
constexpr std::string_view kRejected = "rejected commands";
constexpr std::array<std::pair<std::uint32_t, std::string_view>, 4> kDrops = {
    {{DROP_BASE + 2, "drops with LENGTH"},
     {DROP_BASE + 3, "drops with LINK"},
     {DROP_BASE + 4, "drops with MODE"},
     {DROP_BASE + 5, "drops with VLAN"}}};
constexpr std::string_view kDelivered = "frames that select a queue pair";

std::string outcome_bin(Kind kind, std::string_view outcome) {
    return std::format("X-01 {}, {}", name(kind), outcome);
}

std::string code_bin(Kind kind) { return std::format("X-01 {}", name(kind)); }

std::string fill_bin(std::string_view list, std::string_view fill) {
    return std::format("X-03 {}, {}", list, fill);
}

/// The faults that a command can have, by the table of the plan.
std::vector<Fault> faults_of(Kind kind) {
    switch (kind) {
        case Kind::mac_table_set:
            return {Fault::wrong_length, Fault::wrapping_count, Fault::missing_feature};
        case Kind::vq_pairs_set:
            return {Fault::wrong_length, Fault::wrong_value};
        case Kind::coal_tx_set:
        case Kind::coal_rx_set:
            return {Fault::wrong_length, Fault::missing_feature};
        default:
            return {Fault::wrong_length, Fault::wrong_value, Fault::missing_feature};
    }
}

/// The names of a fill. In the small profile 1 is also the capacity less 1.
std::vector<std::string_view> fills(std::uint64_t count, std::uint32_t capacity) {
    std::vector<std::string_view> names;
    const auto add = [&](std::uint64_t value, std::string_view name) {
        if (count == value) {
            names.push_back(name);
        }
    };
    add(0, "0");
    add(1, "1");
    add(capacity - 1, "capacity - 1");
    add(capacity, "capacity");
    add(std::uint64_t{capacity} + 1, "capacity + 1");
    return names;
}

}  // namespace

Coverage::Coverage() {
    for (const Kind kind : {Kind::promisc, Kind::allmulti, Kind::mac_table_set, Kind::mac_addr_set,
                            Kind::vlan_add, Kind::vlan_del, Kind::vq_pairs_set, Kind::rss_config,
                            Kind::coal_tx_set, Kind::coal_rx_set}) {
        bins_[outcome_bin(kind, "OK")] = 0;
        for (const Fault fault : faults_of(kind)) {
            bins_[outcome_bin(kind, name(fault))] = 0;
        }
    }
    bins_[code_bin(Kind::unknown_class)] = 0;
    bins_[code_bin(Kind::unknown_command)] = 0;
    for (const std::string_view list : {"unicast", "multicast"}) {
        for (const std::string_view fill : {"0", "1", "capacity - 1", "capacity", "capacity + 1"}) {
            bins_[fill_bin(list, fill)] = 0;
        }
    }
    for (const std::string_view name : {kAccepted, kRejected, kDelivered}) {
        activity_[std::string{name}] = 0;
    }
    for (const auto& [value, name] : kDrops) {
        activity_[std::string{name}] = 0;
    }
}

void Coverage::observe(const Observation& entry, const Timeline& before) {
    if (entry.kind == Observed::classify_end) {
        std::string_view name = kDelivered;
        for (const auto& [value, drop] : kDrops) {
            if (entry.value == value) {
                name = drop;
            }
        }
        ++activity_[std::string{name}];
    } else if (before.device.completes_command(entry) && before.host.model().pending()) {
        count_command(before);
    }
}

void Coverage::count_command(const Timeline& before) {
    const auto& pending = before.host.model().pending();
    if (!pending) {
        return;
    }
    const auto& verdict = pending->verdict;
    ++activity_[std::string{verdict.ok() ? kAccepted : kRejected}];
    if (verdict.kind == Kind::unknown_class || verdict.kind == Kind::unknown_command) {
        ++bins_[code_bin(verdict.kind)];
    } else if (verdict.ok()) {
        ++bins_[outcome_bin(verdict.kind, "OK")];
        if (verdict.kind == Kind::mac_table_set) {
            count_fill(before);
        }
    } else if (verdict.faults.size() == 1) {
        // A command with two faults does not show which one was found.
        ++bins_.at(outcome_bin(verdict.kind, name(*verdict.faults.begin())));
    }
}

void Coverage::count_fill(const Timeline& before) {
    const auto& command = before.host.command();
    if (!command || command->bytes.size() > kCommandBytes.largest) {
        // The second count of a truncated list is not in the window.
        return;
    }
    const auto counts = reference::list_counts(command->bytes);
    const auto& limits = before.host.model().limits();
    for (const auto fill : fills(counts.unicast, limits.unicast)) {
        ++bins_.at(fill_bin("unicast", fill));
    }
    for (const auto fill : fills(counts.multicast, limits.multicast)) {
        ++bins_.at(fill_bin("multicast", fill));
    }
}

std::vector<std::string> Coverage::empty_bins() const {
    std::vector<std::string> empty;
    for (const auto& [name, count] : bins_) {
        if (count == 0) {
            empty.push_back(name);
        }
    }
    return empty;
}

std::vector<std::string> Coverage::below_minimum() const {
    constexpr std::uint64_t kCommands = 1'000;
    constexpr std::uint64_t kDropsOfEachReason = 10'000;
    std::vector<std::string> low;
    for (const auto& [name, count] : activity_) {
        const bool drops = name.starts_with("drops");
        // The plan sets no minimum for the frames that select a queue pair.
        const std::uint64_t minimum = drops ? kDropsOfEachReason : kCommands;
        if (name != kDelivered && count < minimum) {
            low.push_back(name);
        }
    }
    return low;
}

void Coverage::add(const Coverage& episode) {
    for (const auto& [name, count] : episode.bins_) {
        bins_[name] += count;
    }
    for (const auto& [name, count] : episode.activity_) {
        activity_[name] += count;
    }
}

}  // namespace nic::checks
