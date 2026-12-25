#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

/// The settings of the host as sets, maps and numbers, from docs/spec/host-interface.md
/// alone. No register, no offset and no code of the firmware or the device model is
/// used here.
namespace nic::reference {

using Address = std::array<std::uint8_t, 6>;
using Key = std::array<std::uint8_t, 40>;

/// The sizes of a profile, from docs/spec/behavior.md.
struct Limits {
    std::uint32_t pairs = 0;
    std::uint32_t unicast = 0;
    std::uint32_t multicast = 0;
};

/// In the order of the bits of `hash_types`.
enum class HashType : std::uint8_t { ipv4, tcpv4, udpv4, ipv6, tcpv6, udpv6 };
inline constexpr std::uint32_t kHashTypes = 6;

struct Rss {
    std::set<HashType> types;
    std::vector<std::uint32_t> table;  ///< Its size is a power of two.
    std::uint32_t unclassified = 0;
    Key key{};
    bool operator==(const Rss&) const = default;
};

struct Coalescing {
    std::uint32_t packets = 0;
    std::uint32_t usecs = 0;
    bool operator==(const Coalescing&) const = default;
};

struct Settings {
    bool promiscuous = false;
    bool all_multicast = false;
    bool unicast_overflow = false;
    bool multicast_overflow = false;
    std::uint32_t pairs = 1;
    Address mac{};
    std::vector<Address> unicast;  ///< In the order of the command.
    std::vector<Address> multicast;
    std::set<std::uint32_t> vlans;
    std::optional<Rss> rss;
    std::map<std::uint32_t, Coalescing> coalescing;  ///< By virtqueue, all below 2P.
    bool operator==(const Settings&) const = default;
};

/// `02:4e:49:43:00:01`
inline constexpr Address kFactoryAddress = {0x02, 0x4E, 0x49, 0x43, 0x00, 0x01};

/// The table of docs/spec/host-interface.md, Reset, with this address.
[[nodiscard]] Settings reset_settings(const Limits& limits, const Address& mac);

/// The first field in which two settings differ.
struct Difference {
    std::string field;
    std::string expected;
    std::string actual;
};
[[nodiscard]] std::optional<Difference> first_difference(const Settings& expected,
                                                         const Settings& actual);

[[nodiscard]] std::string to_string(const Address& address);

}  // namespace nic::reference
