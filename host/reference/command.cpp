#include "host/reference/command.hpp"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "host/reference/settings.hpp"

namespace nic::reference {
namespace {

constexpr std::size_t kWindow = 4096;
constexpr std::uint32_t kLargestVlan = 4095;
constexpr std::uint64_t kLargestTable = 128;

/// The number in `size` bytes from `offset` on, lowest byte first.
std::uint64_t number(Bytes data, std::uint64_t offset, std::uint64_t size) {
    std::uint64_t value = 0;
    for (std::uint64_t i = size; i > 0; --i) {
        value = (value << 8U) | data[offset + i - 1];
    }
    return value;
}

constexpr std::uint32_t kControlQueue = 17;

/// The feature that a command needs beside CTRL_VQ.
std::uint32_t feature_bit(Kind kind) {
    switch (kind) {
        case Kind::promisc:
        case Kind::allmulti:
        case Kind::mac_table_set:
            return 18;
        case Kind::mac_addr_set:
            return 23;
        case Kind::vlan_add:
        case Kind::vlan_del:
            return 19;
        case Kind::vq_pairs_set:
            return 22;
        case Kind::rss_config:
            return 60;
        case Kind::coal_tx_set:
        case Kind::coal_rx_set:
            return 53;
        case Kind::unknown_command:
        case Kind::unknown_class:
            break;
    }
    return kControlQueue;
}

/// 8 + 6 * (nu + nm). A length that is right only modulo 2^32 is a wrapping count.
void judge_mac_table(Bytes data, Verdict& verdict) {
    constexpr std::uint64_t kSmallest = 8;
    if (data.size() < kSmallest) {
        verdict.faults.insert(Fault::wrong_length);
        return;
    }
    const std::uint64_t unicast = number(data, 0, 4);
    // Where a reader that computes in 32 bits looks for the second count.
    const std::uint64_t place = (4 + (6 * unicast)) & 0xFFFFFFFFU;
    if (place + 4 > data.size()) {
        verdict.faults.insert(Fault::wrong_length);
        return;
    }
    const std::uint64_t multicast = number(data, place, 4);
    const std::uint64_t length = 8 + (6 * (unicast + multicast));
    if (length == data.size()) {
        return;
    }
    const bool wraps = (length & 0xFFFFFFFFU) == data.size();
    verdict.faults.insert(wraps ? Fault::wrapping_count : Fault::wrong_length);
}

/// The fields of RSS_CONFIG as far as the data reaches.
void judge_rss(Bytes data, const Limits& limits, Verdict& verdict) {
    constexpr std::uint64_t kTable = 8;
    if (data.size() < kTable) {
        verdict.faults.insert(Fault::wrong_length);
        return;
    }
    const auto require = [&](bool legal) {
        if (!legal) {
            verdict.faults.insert(Fault::wrong_value);
        }
    };
    const std::uint64_t entries = number(data, 4, 2) + 1;
    require(number(data, 0, 4) < (1U << kHashTypes));
    require(std::has_single_bit(entries) && entries <= kLargestTable);
    require(number(data, 6, 2) < limits.pairs);
    const std::uint64_t behind = kTable + (2 * entries);
    for (std::uint64_t place = kTable; place < behind && place + 2 <= data.size(); place += 2) {
        require(number(data, place, 2) < limits.pairs);
    }
    if (behind + 2 <= data.size()) {
        const std::uint64_t largest_tx = number(data, behind, 2);
        require(largest_tx >= 1 && largest_tx <= limits.pairs);
    }
    if (behind + 3 > data.size()) {
        verdict.faults.insert(Fault::wrong_length);
        return;
    }
    const std::uint64_t key = number(data, behind + 2, 1);
    require(key == Key{}.size());
    if (data.size() != behind + 3 + key) {
        verdict.faults.insert(Fault::wrong_length);
    }
}

void judge_value(Bytes data, std::uint64_t size, Verdict& verdict, auto legal) {
    if (data.size() != size) {
        verdict.faults.insert(Fault::wrong_length);
    } else if (!legal(number(data, 0, size))) {
        verdict.faults.insert(Fault::wrong_value);
    }
}

void judge_data(Bytes data, const Limits& limits, Verdict& verdict) {
    const auto any = [](std::uint64_t) { return true; };
    switch (verdict.kind) {
        case Kind::promisc:
        case Kind::allmulti:
            judge_value(data, 1, verdict, [](std::uint64_t value) { return value <= 1; });
            break;
        case Kind::mac_table_set:
            judge_mac_table(data, verdict);
            break;
        case Kind::mac_addr_set:
            judge_value(data, 6, verdict, [](std::uint64_t value) { return (value & 1U) == 0; });
            break;
        case Kind::vlan_add:
        case Kind::vlan_del:
            judge_value(data, 2, verdict,
                        [](std::uint64_t value) { return value <= kLargestVlan; });
            break;
        case Kind::vq_pairs_set:
            judge_value(data, 2, verdict,
                        [&](std::uint64_t value) { return value >= 1 && value <= limits.pairs; });
            break;
        case Kind::rss_config:
            judge_rss(data, limits, verdict);
            break;
        case Kind::coal_tx_set:
        case Kind::coal_rx_set:
            judge_value(data, 8, verdict, any);
            break;
        case Kind::unknown_command:
        case Kind::unknown_class:
            verdict.faults.insert(Fault::unknown_code);
            break;
    }
}

/// The rule of the effect, or of a wrong value.
std::string_view own_rule(Bytes command, Kind kind, const Limits& limits) {
    switch (kind) {
        case Kind::mac_table_set:
            if (command.size() > kWindow) {
                return "CTL-13";
            }
            if (command.size() >= 6 && number(command, 2, 4) > limits.unicast) {
                return "CTL-11";
            }
            if (command.size() >= 10 + (6 * number(command, 2, 4)) &&
                number(command, 6 + (6 * number(command, 2, 4)), 4) > limits.multicast) {
                return "CTL-12";
            }
            return "CTL-10";
        case Kind::mac_addr_set:
            return "CTL-14";
        case Kind::vlan_add:
        case Kind::vlan_del:
            return "CTL-15";
        case Kind::vq_pairs_set:
            return "CTL-16";
        case Kind::rss_config:
            return "CTL-20";
        case Kind::coal_tx_set:
        case Kind::coal_rx_set:
            return "COA-04";
        default:
            return "CTL-01";
    }
}

std::string_view rule_of(Bytes command, const Verdict& verdict, const Limits& limits) {
    if (verdict.faults.contains(Fault::missing_feature)) {
        return "HIF-02";
    }
    if (verdict.faults.contains(Fault::wrapping_count)) {
        return "CTL-18";
    }
    if (verdict.faults.contains(Fault::wrong_value)) {
        return own_rule(command, verdict.kind, limits);
    }
    if (!verdict.ok()) {
        return command.size() > kWindow ? "CTL-13" : "CTL-01";
    }
    return own_rule(command, verdict.kind, limits);
}

Address address_at(Bytes data, std::uint64_t offset) {
    Address address{};
    std::ranges::copy(data.subspan(offset, address.size()), address.begin());
    return address;
}

/// A list that does not fit is empty, and its overflow mode is on.
struct List {
    std::vector<Address> entries;
    bool overflow = false;
};

List list_at(Bytes data, std::uint64_t offset, std::uint32_t capacity) {
    const std::uint64_t count = number(data, offset, 4);
    List list{.entries = {}, .overflow = count > capacity};
    for (std::uint64_t i = 0; i < count && !list.overflow; ++i) {
        list.entries.push_back(address_at(data, offset + 4 + (6 * i)));
    }
    return list;
}

void replace_lists(Bytes command, const Limits& limits, Settings& settings) {
    List unicast{.entries = {}, .overflow = true};
    List multicast = unicast;
    if (command.size() <= kWindow) {
        const Bytes data = command.subspan(2);
        unicast = list_at(data, 0, limits.unicast);
        multicast = list_at(data, 4 + (6 * number(data, 0, 4)), limits.multicast);
    }
    settings.unicast = std::move(unicast.entries);
    settings.unicast_overflow = unicast.overflow;
    settings.multicast = std::move(multicast.entries);
    settings.multicast_overflow = multicast.overflow;
}

Rss rss_of(Bytes data) {
    Rss rss;
    const std::uint64_t types = number(data, 0, 4);
    for (std::uint32_t type = 0; type < kHashTypes; ++type) {
        if (((types >> type) & 1U) != 0) {
            rss.types.insert(static_cast<HashType>(type));
        }
    }
    const std::uint64_t entries = number(data, 4, 2) + 1;
    rss.unclassified = static_cast<std::uint32_t>(number(data, 6, 2));
    for (std::uint64_t i = 0; i < entries; ++i) {
        rss.table.push_back(static_cast<std::uint32_t>(number(data, 8 + (2 * i), 2)));
    }
    std::ranges::copy(data.subspan(8 + (2 * entries) + 3, rss.key.size()), rss.key.begin());
    return rss;
}

}  // namespace

std::string_view name(Kind kind) {
    switch (kind) {
        case Kind::promisc:
            return "PROMISC";
        case Kind::allmulti:
            return "ALLMULTI";
        case Kind::mac_table_set:
            return "MAC_TABLE_SET";
        case Kind::mac_addr_set:
            return "MAC_ADDR_SET";
        case Kind::vlan_add:
            return "VLAN_ADD";
        case Kind::vlan_del:
            return "VLAN_DEL";
        case Kind::vq_pairs_set:
            return "VQ_PAIRS_SET";
        case Kind::rss_config:
            return "RSS_CONFIG";
        case Kind::coal_tx_set:
            return "COAL_TX_SET";
        case Kind::coal_rx_set:
            return "COAL_RX_SET";
        case Kind::unknown_command:
            return "unknown command";
        case Kind::unknown_class:
            return "unknown class";
    }
    std::unreachable();
}

std::string_view name(Fault fault) {
    switch (fault) {
        case Fault::wrong_length:
            return "wrong length";
        case Fault::wrong_value:
            return "wrong value";
        case Fault::wrapping_count:
            return "wrapping count";
        case Fault::missing_feature:
            return "missing feature";
        case Fault::unknown_code:
            return "unknown code";
    }
    std::unreachable();
}

Kind kind_of(Bytes command) {
    const auto pick = [&](Kind zero, Kind one) {
        if (command[1] > 1) {
            return Kind::unknown_command;
        }
        return command[1] == 0 ? zero : one;
    };
    switch (command[0]) {
        case 0:
            return pick(Kind::promisc, Kind::allmulti);
        case 1:
            return pick(Kind::mac_table_set, Kind::mac_addr_set);
        case 2:
            return pick(Kind::vlan_add, Kind::vlan_del);
        case 4:
            return pick(Kind::vq_pairs_set, Kind::rss_config);
        case 6:
            return pick(Kind::coal_tx_set, Kind::coal_rx_set);
        default:
            return Kind::unknown_class;
    }
}

Verdict judge(Bytes command, std::uint64_t features, const Limits& limits) {
    Verdict verdict{.kind = kind_of(command), .faults = {}, .rule = {}};
    const bool known = verdict.kind != Kind::unknown_command && verdict.kind != Kind::unknown_class;
    // Every command needs CTRL_VQ, and its own feature.
    const std::uint64_t needed =
        (std::uint64_t{1} << kControlQueue) | (std::uint64_t{1} << feature_bit(verdict.kind));
    if (known && (features & needed) != needed) {
        verdict.faults.insert(Fault::missing_feature);
    }
    // CTL-13: a list that is longer than the window is legal, whatever it holds.
    if (command.size() <= kWindow || verdict.kind != Kind::mac_table_set) {
        judge_data(command.subspan(2), limits, verdict);
        if (known && command.size() > kWindow) {
            verdict.faults.insert(Fault::wrong_length);
        }
    }
    verdict.rule = rule_of(command, verdict, limits);
    return verdict;
}

Settings apply(Bytes command, const Settings& before, const Limits& limits) {
    Settings settings = before;
    const Bytes data = command.subspan(2);
    const auto value = [&] { return static_cast<std::uint32_t>(number(data, 0, 2)); };
    const auto coalesce = [&](std::uint32_t first) {
        for (std::uint32_t queue = first; queue < 2 * limits.pairs; queue += 2) {
            settings.coalescing[queue] = {.packets = static_cast<std::uint32_t>(number(data, 0, 4)),
                                          .usecs = static_cast<std::uint32_t>(number(data, 4, 4))};
        }
    };
    switch (kind_of(command)) {
        case Kind::promisc:
            settings.promiscuous = data[0] == 1;
            break;
        case Kind::allmulti:
            settings.all_multicast = data[0] == 1;
            break;
        case Kind::mac_table_set:
            replace_lists(command, limits, settings);
            break;
        case Kind::mac_addr_set:
            settings.mac = address_at(data, 0);
            break;
        case Kind::vlan_add:
            settings.vlans.insert(value());
            break;
        case Kind::vlan_del:
            settings.vlans.erase(value());
            break;
        case Kind::vq_pairs_set:
            settings.pairs = value();
            settings.rss.reset();
            break;
        case Kind::rss_config:
            settings.rss = rss_of(data);
            break;
        case Kind::coal_tx_set:
            coalesce(1);
            break;
        case Kind::coal_rx_set:
            coalesce(0);
            break;
        case Kind::unknown_command:
        case Kind::unknown_class:
            break;
    }
    return settings;
}

ListCounts list_counts(Bytes command) {
    const std::uint64_t unicast = number(command, 2, 4);
    return {.unicast = unicast, .multicast = number(command, 6 + (6 * unicast), 4)};
}

const Model::Execution& Model::post(Bytes command, std::uint64_t features) {
    const Verdict verdict = judge(command, features, limits_);
    return pending_.emplace(verdict, verdict.ok() ? apply(command, settings_, limits_) : settings_);
}

void Model::complete() {
    if (pending_) {
        settings_ = pending_->after;
        pending_.reset();
    }
}

void Model::drop(bool committed) {
    if (committed) {
        complete();
    }
    pending_.reset();
}

void Model::reset() {
    settings_ = reset_settings(limits_, settings_.mac);
    pending_.reset();
}

std::vector<Settings> Model::legal() const {
    std::vector<Settings> sets = {settings_};
    if (pending_ && pending_->after != settings_) {
        sets.push_back(pending_->after);
    }
    return sets;
}

}  // namespace nic::reference
