#include "host/random/commands.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iterator>
#include <optional>
#include <span>
#include <stdexcept>
#include <vector>

#include "host/random/operation.hpp"
#include "host/random/random.hpp"
#include "host/reference/classifier.hpp"
#include "host/reference/command.hpp"
#include "host/reference/settings.hpp"

namespace nic::random {
namespace {

using reference::Address;
using reference::Fault;
using reference::Kind;
using reference::Limits;
using reference::Settings;

constexpr std::size_t kWindow = 4096;
/// More addresses than this do not fit the window: 2 + 8 + 6 * 681 = 4,096.
constexpr std::uint32_t kMostAddresses = 681;
constexpr std::uint32_t kLargestVlan = 4095;
constexpr std::uint32_t kKeyBytes = 40;

/// Class, command and the feature bit, from the tables of commands and features.
struct Code {
    Kind kind;
    std::uint8_t number_class;
    std::uint8_t number;
    std::uint32_t feature;
};
constexpr std::array<Code, 10> kCodes = {
    {{.kind = Kind::promisc, .number_class = 0, .number = 0, .feature = 18},
     {.kind = Kind::allmulti, .number_class = 0, .number = 1, .feature = 18},
     {.kind = Kind::mac_table_set, .number_class = 1, .number = 0, .feature = 18},
     {.kind = Kind::mac_addr_set, .number_class = 1, .number = 1, .feature = 23},
     {.kind = Kind::vlan_add, .number_class = 2, .number = 0, .feature = 19},
     {.kind = Kind::vlan_del, .number_class = 2, .number = 1, .feature = 19},
     {.kind = Kind::vq_pairs_set, .number_class = 4, .number = 0, .feature = 22},
     {.kind = Kind::rss_config, .number_class = 4, .number = 1, .feature = 60},
     {.kind = Kind::coal_tx_set, .number_class = 6, .number = 0, .feature = 53},
     {.kind = Kind::coal_rx_set, .number_class = 6, .number = 1, .feature = 53}}};

void put(ByteString& bytes, std::uint64_t value, std::size_t size) {
    for (std::size_t i = 0; i < size; ++i) {
        bytes.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
    }
}

void put_random(Random& random, ByteString& bytes, std::uint64_t size) {
    for (std::uint64_t i = 0; i < size; ++i) {
        bytes.push_back(random.byte());
    }
}

/// The columns of X-01 that exist for a command whose feature is there.
std::vector<Fault> own_faults(Kind kind) {
    switch (kind) {
        case Kind::mac_table_set:
            return {Fault::wrong_length, Fault::wrapping_count};
        case Kind::coal_tx_set:
        case Kind::coal_rx_set:
            return {Fault::wrong_length};
        default:
            return {Fault::wrong_length, Fault::wrong_value};
    }
}

/// The counts that X-03 asks for, some between them, and some far above.
std::uint32_t list_size(Random& random, std::uint32_t capacity) {
    const std::uint64_t kind = random.below(8);
    switch (kind) {
        case 0:
            return 0;
        case 1:
            return 1;
        case 2:
            return capacity - 1;
        case 3:
        case 4:
            return capacity;
        case 5:
            return capacity + 1;
        case 6:
            return static_cast<std::uint32_t>(random.between(0, capacity));
        default:
            return static_cast<std::uint32_t>(random.between(0, kMostAddresses / 2));
    }
}

void put_list(Random& random, ByteString& bytes, std::uint32_t count, bool unicast) {
    put(bytes, count, 4);
    for (std::uint32_t i = 0; i < count; ++i) {
        // An entry may also be one of the other kind.
        const bool other = random.percent(3);
        const Address address =
            unicast != other ? unicast_address(random) : multicast_address(random);
        std::ranges::copy(address, std::back_inserter(bytes));
    }
}

void put_mac_table(Random& random, ByteString& bytes, const Limits& limits,
                   std::optional<ListSizes> sizes) {
    if (!sizes) {
        sizes.emplace();
        sizes->unicast = list_size(random, limits.unicast);
        sizes->multicast = list_size(random, limits.multicast);
    }
    put_list(random, bytes, sizes->unicast, true);
    put_list(random, bytes, sizes->multicast, false);
}

/// RSS_CONFIG field by field, so that one of them can be wrong.
struct RssFields {
    std::uint32_t types = 0;
    std::uint32_t entries = 1;
    std::uint32_t unclassified = 0;
    std::vector<std::uint32_t> table;
    std::uint32_t largest_tx = 1;
    ByteString key;
};

RssFields rss_fields(Random& random, const Limits& limits) {
    RssFields fields;
    fields.types = static_cast<std::uint32_t>(random.below(1U << reference::kHashTypes));
    fields.entries = 1U << random.below(8);
    fields.unclassified = static_cast<std::uint32_t>(random.below(limits.pairs));
    for (std::uint32_t i = 0; i < fields.entries; ++i) {
        fields.table.push_back(static_cast<std::uint32_t>(random.below(limits.pairs)));
    }
    fields.largest_tx = static_cast<std::uint32_t>(random.between(1, limits.pairs));
    if (random.percent(30)) {
        fields.key.assign(reference::kExampleKey.begin(), reference::kExampleKey.end());
    } else {
        put_random(random, fields.key, kKeyBytes);
    }
    return fields;
}

void break_rss(Random& random, RssFields& fields, const Limits& limits) {
    const auto too_large = [&] {
        return static_cast<std::uint32_t>(
            random.percent(50) ? limits.pairs : random.between(limits.pairs, 0xFFFF));
    };
    switch (random.below(6)) {
        case 0:
            fields.types |= 0x40U << random.below(26);
            break;
        case 1:
            // No power of two, or one above 128. The table has the size that the mask says.
            fields.entries = random.percent(30)
                                 ? 256
                                 : static_cast<std::uint32_t>((random.between(1, 200) * 2) + 1);
            fields.table.assign(fields.entries, 0);
            break;
        case 2:
            fields.unclassified = too_large();
            break;
        case 3:
            fields.table.at(random.below(fields.table.size())) = too_large();
            break;
        case 4:
            fields.largest_tx = random.percent(50) ? 0 : too_large() + 1;
            break;
        default:
            // The length byte and the bytes agree with each other, but it is not 40.
            fields.key.resize(random.percent(50) ? kKeyBytes - 1 : random.between(41, 255));
            break;
    }
}

void put_rss(Random& random, ByteString& bytes, const Limits& limits, bool wrong) {
    RssFields fields = rss_fields(random, limits);
    if (wrong) {
        break_rss(random, fields, limits);
    }
    put(bytes, fields.types, 4);
    put(bytes, fields.entries - 1, 2);
    put(bytes, fields.unclassified, 2);
    for (const std::uint32_t entry : fields.table) {
        put(bytes, entry, 2);
    }
    put(bytes, fields.largest_tx, 2);
    put(bytes, fields.key.size(), 1);
    std::ranges::copy(fields.key, std::back_inserter(bytes));
}

std::uint32_t coalescing_value(Random& random) {
    constexpr std::array<std::uint32_t, 5> kValues = {0, 1, 2, 64, 0xFFFFFFFF};
    return random.percent(60) ? random.pick(kValues) : random.word();
}

void put_vlan(Random& random, ByteString& bytes, Kind kind, const Settings& settings) {
    // Half of the time an identifier that is in the filter.
    if (kind == Kind::vlan_del && !settings.vlans.empty() && random.percent(50)) {
        const std::uint64_t place = random.below(settings.vlans.size());
        put(bytes, *std::next(settings.vlans.begin(), static_cast<std::ptrdiff_t>(place)), 2);
        return;
    }
    put(bytes, vlan_identifier(random), 2);
}

/// From one above the largest number to the largest that two bytes hold.
void put_wrong_vlan(Random& random, ByteString& bytes) {
    put(bytes, random.percent(50) ? kLargestVlan + 1 : random.between(kLargestVlan + 1, 0xFFFF), 2);
}

void put_pairs(Random& random, ByteString& bytes, const Limits& limits, bool wrong) {
    if (!wrong) {
        put(bytes, random.between(1, limits.pairs), 2);
        return;
    }
    const std::uint64_t above = random.between(limits.pairs + 1, 0xFFFF);
    const std::array<std::uint64_t, 3> values = {0, limits.pairs + 1, above};
    put(bytes, random.pick(values), 2);
}

/// `wrong` asks for a value that no command allows, with the right length.
void put_data(Random& random, ByteString& bytes, Kind kind, const Settings& settings,
              const Limits& limits, std::optional<ListSizes> sizes, bool wrong) {
    switch (kind) {
        case Kind::promisc:
            // Promiscuous mode hides the filters, so it is mostly off.
            if (wrong) {
                put(bytes, random.between(2, 255), 1);
            } else {
                put(bytes, random.percent(20) ? 1 : 0, 1);
            }
            break;
        case Kind::allmulti:
            put(bytes, wrong ? random.between(2, 255) : random.below(2), 1);
            break;
        case Kind::mac_table_set:
            put_mac_table(random, bytes, limits, sizes);
            break;
        case Kind::mac_addr_set: {
            const Address address = wrong ? multicast_address(random) : unicast_address(random);
            std::ranges::copy(address, std::back_inserter(bytes));
            break;
        }
        case Kind::vlan_add:
        case Kind::vlan_del:
            if (wrong) {
                put_wrong_vlan(random, bytes);
            } else {
                put_vlan(random, bytes, kind, settings);
            }
            break;
        case Kind::vq_pairs_set:
            put_pairs(random, bytes, limits, wrong);
            break;
        case Kind::rss_config:
            put_rss(random, bytes, limits, wrong);
            break;
        case Kind::coal_tx_set:
        case Kind::coal_rx_set:
            put(bytes, coalescing_value(random), 4);
            put(bytes, coalescing_value(random), 4);
            break;
        case Kind::unknown_command:
        case Kind::unknown_class:
            put_random(random, bytes, random.below(12));
            break;
    }
}

void put_code(Random& random, ByteString& bytes, Kind kind) {
    if (kind == Kind::unknown_class) {
        std::uint8_t number = random.byte();
        while (std::ranges::contains(kCodes, number, &Code::number_class)) {
            number =
                random.percent(50) ? static_cast<std::uint8_t>(random.below(16)) : random.byte();
        }
        bytes.push_back(number);
        bytes.push_back(static_cast<std::uint8_t>(random.below(3)));
        return;
    }
    if (kind == Kind::unknown_command) {
        bytes.push_back(random.pick(kCodes).number_class);
        bytes.push_back(static_cast<std::uint8_t>(random.percent(50) ? 2 : random.between(2, 255)));
        return;
    }
    const auto* const code = std::ranges::find(kCodes, kind, &Code::kind);
    bytes.push_back(code->number_class);
    bytes.push_back(code->number);
}

/// Cut anywhere behind the two codes, or too long. A longer MAC_TABLE_SET stays inside the
/// window, because behind it every one is legal (CTL-13).
void change_length(Random& random, ByteString& bytes, Kind kind) {
    const std::uint64_t way = random.below(10);
    if (way < 5 && bytes.size() > 2) {
        bytes.resize(random.percent(40) ? bytes.size() - 1 : random.between(2, bytes.size() - 1));
    } else if (way < 9 || kind == Kind::mac_table_set) {
        put_random(random, bytes, random.percent(50) ? 1 : random.between(1, 16));
    } else {
        put_random(random, bytes, kWindow + random.between(1, 64) - bytes.size());
    }
}

/// 6 * 2^31 is a multiple of 2^32. No other change of one count keeps the length right.
void wrap_counts(Random& random, ByteString& bytes) {
    constexpr std::size_t kTop = 3;
    const std::uint64_t which = random.between(1, 3);
    const std::size_t second = 6 + (6 * reference::list_counts(bytes).unicast);
    if ((which & 1U) != 0) {
        bytes.at(2 + kTop) |= 0x80U;
    }
    if ((which & 2U) != 0) {
        bytes.at(second + kTop) |= 0x80U;
    }
}

ByteString draw(Random& random, const CommandChoice& choice, const Settings& settings,
                const Limits& limits, std::optional<ListSizes> sizes) {
    ByteString bytes;
    put_code(random, bytes, choice.kind);
    put_data(random, bytes, choice.kind, settings, limits, sizes,
             choice.fault == Fault::wrong_value);
    if (choice.fault == Fault::wrong_length) {
        change_length(random, bytes, choice.kind);
    } else if (choice.fault == Fault::wrapping_count) {
        wrap_counts(random, bytes);
    } else if (choice.kind == Kind::mac_table_set && !sizes && random.percent(4)) {
        // Longer than the window, whatever it holds.
        put_random(random, bytes, kWindow + random.between(1, 2'000) - bytes.size());
    }
    return bytes;
}

/// Whether the reference model finds exactly the fault of this choice.
bool confirmed(const ByteString& bytes, const CommandChoice& choice, const Limits& limits) {
    std::uint64_t features = ~std::uint64_t{0};
    if (choice.fault == Fault::missing_feature) {
        const auto* const code = std::ranges::find(kCodes, choice.kind, &Code::kind);
        features ^= std::uint64_t{1} << code->feature;
    }
    const auto verdict = reference::judge(bytes, features, limits);
    const bool one = choice.fault ? verdict.faults == std::set{*choice.fault} : verdict.ok();
    return verdict.kind == choice.kind && one;
}

}  // namespace

std::vector<CommandChoice> command_choices(std::uint64_t features) {
    std::vector<CommandChoice> choices;
    for (const Code& code : kCodes) {
        if (((features >> code.feature) & 1U) == 0) {
            choices.push_back({.kind = code.kind, .fault = Fault::missing_feature});
            continue;
        }
        choices.push_back({.kind = code.kind, .fault = std::nullopt});
        for (const Fault fault : own_faults(code.kind)) {
            choices.push_back({.kind = code.kind, .fault = fault});
        }
    }
    choices.push_back({.kind = Kind::unknown_command, .fault = Fault::unknown_code});
    choices.push_back({.kind = Kind::unknown_class, .fault = Fault::unknown_code});
    return choices;
}

ByteString command_bytes(Random& random, const CommandChoice& choice, const Settings& settings,
                         const Limits& limits, std::optional<ListSizes> sizes) {
    // A changed length can come out right by chance, above all in a list of addresses.
    constexpr std::uint32_t kAttempts = 100;
    for (std::uint32_t attempt = 0; attempt < kAttempts; ++attempt) {
        ByteString bytes = draw(random, choice, settings, limits, sizes);
        if (confirmed(bytes, choice, limits)) {
            return bytes;
        }
    }
    throw std::logic_error{std::format("no bytes for {} with {}", name(choice.kind),
                                       choice.fault ? name(*choice.fault) : "no fault")};
}

ByteString wild_command(Random& random) {
    ByteString bytes;
    if (random.percent(70)) {
        const Code& code = random.pick(kCodes);
        bytes = {code.number_class, code.number};
    } else {
        put_random(random, bytes, 2);
    }
    const std::uint64_t kind = random.below(20);
    if (kind == 0) {
        put_random(random, bytes, random.between(4'000, 8'000));
    } else {
        put_random(random, bytes, random.below(kind < 5 ? 400 : 20));
    }
    return bytes;
}

Address unicast_address(Random& random) {
    if (random.percent(3)) {
        return random.percent(50) ? Address{} : reference::kFactoryAddress;
    }
    Address address = {0x02, 0x11, 0x22, 0x33, 0x44, 0x00};
    address.back() = static_cast<std::uint8_t>(random.below(40));
    if (random.percent(20)) {
        // Differs from another one in the first bytes only.
        address.at(1) = static_cast<std::uint8_t>(random.below(4));
    }
    return address;
}

Address multicast_address(Random& random) {
    if (random.percent(3)) {
        return {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    }
    Address address = {0x01, 0x00, 0x5E, 0x00, 0x00, 0x00};
    if (random.percent(30)) {
        address = {0x33, 0x33, 0x00, 0x00, 0x00, 0x00};
    }
    address.back() = static_cast<std::uint8_t>(random.below(48));
    return address;
}

std::uint32_t vlan_identifier(Random& random) {
    // The ends of the bitmap and of some of its words, and a few that repeat.
    constexpr std::array<std::uint32_t, 12> kValues = {0,  1,   31,  32,    63,    64,
                                                       99, 100, 101, 2'048, 4'094, 4'095};
    return random.percent(70) ? random.pick(kValues)
                              : static_cast<std::uint32_t>(random.below(kLargestVlan + 1));
}

}  // namespace nic::random
