#include "host/reference/settings.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace nic::reference {
namespace {

struct Field {
    std::string name;
    std::string value;
    bool operator==(const Field&) const = default;
};

std::string bytes(std::span<const std::uint8_t> values) {
    std::string text;
    for (const std::uint8_t value : values) {
        text += std::format("{}{:02x}", text.empty() ? "" : ":", value);
    }
    return text;
}

template <typename Range>
std::string numbers(const Range& values) {
    std::string text;
    for (const auto value : values) {
        text += std::format("{}{}", text.empty() ? "" : " ", static_cast<std::uint32_t>(value));
    }
    return text.empty() ? "none" : text;
}

void add_list(std::vector<Field>& fields, const std::string& name,
              const std::vector<Address>& entries) {
    fields.push_back({.name = name + " count", .value = std::to_string(entries.size())});
    for (std::size_t i = 0; i < entries.size(); ++i) {
        fields.push_back(
            {.name = std::format("{} entry {}", name, i), .value = to_string(entries[i])});
    }
}

/// Every field, with a name for a report. Fields that do not exist are left out.
std::vector<Field> fields_of(const Settings& settings) {
    const auto flag = [](std::string name, bool on) {
        return Field{.name = std::move(name), .value = on ? "on" : "off"};
    };
    std::vector<Field> fields = {flag("promiscuous", settings.promiscuous),
                                 flag("all-multicast", settings.all_multicast),
                                 flag("unicast overflow", settings.unicast_overflow),
                                 flag("multicast overflow", settings.multicast_overflow)};
    fields.push_back({.name = "pairs", .value = std::to_string(settings.pairs)});
    fields.push_back({.name = "MAC address", .value = to_string(settings.mac)});
    add_list(fields, "unicast", settings.unicast);
    add_list(fields, "multicast", settings.multicast);
    fields.push_back({.name = "VLAN filter", .value = numbers(settings.vlans)});
    fields.push_back(flag("RSS", settings.rss.has_value()));
    if (settings.rss) {
        fields.push_back({.name = "hash types", .value = numbers(settings.rss->types)});
        fields.push_back(
            {.name = "unclassified", .value = std::to_string(settings.rss->unclassified)});
        fields.push_back({.name = "RSS table", .value = numbers(settings.rss->table)});
        fields.push_back({.name = "RSS key", .value = bytes(settings.rss->key)});
    }
    for (const auto& [queue, value] : settings.coalescing) {
        fields.push_back({.name = std::format("coalescing of virtqueue {}", queue),
                          .value = std::format("{}, {}", value.packets, value.usecs)});
    }
    return fields;
}

}  // namespace

std::string to_string(const Address& address) { return bytes(address); }

Settings reset_settings(const Limits& limits, const Address& mac) {
    Settings settings;
    settings.mac = mac;
    for (std::uint32_t queue = 0; queue < 2 * limits.pairs; ++queue) {
        settings.coalescing[queue] = {};
    }
    return settings;
}

std::optional<Difference> first_difference(const Settings& expected, const Settings& actual) {
    if (expected == actual) {
        return std::nullopt;
    }
    const std::vector<Field> wanted = fields_of(expected);
    const std::vector<Field> found = fields_of(actual);
    const auto [one, other] = std::ranges::mismatch(wanted, found);
    if (one == wanted.end() || other == found.end()) {
        return Difference{.field = "number of fields",
                          .expected = std::to_string(wanted.size()),
                          .actual = std::to_string(found.size())};
    }
    return Difference{.field = one->name, .expected = one->value, .actual = other->value};
}

}  // namespace nic::reference
