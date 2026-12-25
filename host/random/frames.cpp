#include "host/random/frames.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <span>
#include <vector>

#include "host/random/commands.hpp"
#include "host/random/operation.hpp"
#include "host/random/random.hpp"
#include "host/reference/settings.hpp"

namespace nic::random {
namespace {

using reference::Address;
using reference::Settings;

constexpr std::uint64_t kShortest = 14;
constexpr std::uint64_t kLongest = 1518;
constexpr std::uint32_t kTagType = 0x8100;

/// Numbers in a packet have the highest byte first.
void put16(ByteString& bytes, std::uint64_t value) {
    bytes.push_back(static_cast<std::uint8_t>(value >> 8U));
    bytes.push_back(static_cast<std::uint8_t>(value));
}

void put_random(Random& random, ByteString& bytes, std::uint64_t size) {
    for (std::uint64_t i = 0; i < size; ++i) {
        bytes.push_back(random.byte());
    }
}

void put_address(ByteString& bytes, const Address& address) {
    std::ranges::copy(address, std::back_inserter(bytes));
}

/// One draw in twenty: this field gets a value that does not fit the packet.
bool odd(Random& random) { return random.percent(5); }

std::uint8_t protocol(Random& random) {
    constexpr std::array<std::uint8_t, 5> kProtocols = {6, 6, 17, 17, 1};
    return random.pick(kProtocols);
}

void put_ipv4(Random& random, ByteString& bytes) {
    constexpr std::uint64_t kHeader = 20;
    const std::uint64_t options = random.percent(20) ? 4 * random.between(1, 10) : 0;
    const std::uint64_t payload = random.percent(15) ? random.below(4) : random.between(4, 40);
    std::uint64_t first = 0x40U | ((kHeader + options) / 4);
    if (odd(random)) {
        first = random.byte();
    }
    std::uint64_t total = kHeader + options + payload;
    if (odd(random)) {
        total = random.below(80);
    }
    bytes.push_back(static_cast<std::uint8_t>(first));
    bytes.push_back(0);
    put16(bytes, total);
    put16(bytes, random.below(0x10000));
    // More fragments, an offset, or only the bit that forbids fragments.
    constexpr std::array<std::uint64_t, 4> kFragments = {0x2000, 0x0001, 0x2004, 0x4000};
    put16(bytes, random.percent(15) ? random.pick(kFragments) : 0);
    bytes.push_back(64);
    bytes.push_back(protocol(random));
    put16(bytes, 0);
    // Addresses, options, ports and what follows.
    put_random(random, bytes, 8 + options + payload);
}

void put_ipv6(Random& random, ByteString& bytes) {
    const std::uint64_t payload = random.percent(15) ? random.below(4) : random.between(4, 40);
    bytes.push_back(odd(random) ? random.byte() : std::uint8_t{0x60});
    put_random(random, bytes, 3);
    put16(bytes, odd(random) ? random.below(80) : payload);
    // Sometimes an extension header: hop-by-hop options or a fragment.
    constexpr std::array<std::uint8_t, 2> kExtensions = {0, 44};
    bytes.push_back(random.percent(15) ? random.pick(kExtensions) : protocol(random));
    bytes.push_back(64);
    put_random(random, bytes, 32 + payload);
}

/// The type field and what is behind it.
void put_packet(Random& random, ByteString& bytes) {
    const std::uint64_t kind = random.below(10);
    if (kind < 5) {
        put16(bytes, 0x0800);
        put_ipv4(random, bytes);
    } else if (kind < 9) {
        put16(bytes, 0x86DD);
        put_ipv6(random, bytes);
    } else {
        constexpr std::array<std::uint64_t, 4> kOther = {0x0806, 0x88A8, kTagType, 0x0000};
        put16(bytes, random.pick(kOther));
        put_random(random, bytes, random.below(48));
    }
}

bool holds(std::span<const Address> list, const Address& address) {
    return std::ranges::contains(list, address);
}

/// An address that the filters refuse, if they refuse any of the shared ones.
Address refused_address(Random& random, const Settings& settings) {
    constexpr std::uint32_t kAttempts = 20;
    const bool unicast_open = settings.unicast_overflow;
    const bool multicast_open = settings.multicast_overflow || settings.all_multicast;
    const bool unicast = multicast_open || (!unicast_open && random.percent(50));
    Address address = unicast ? unicast_address(random) : multicast_address(random);
    for (std::uint32_t attempt = 0; attempt < kAttempts; ++attempt) {
        const bool known = unicast ? address == settings.mac || holds(settings.unicast, address)
                                   : address.front() == 0xFF || holds(settings.multicast, address);
        if (!known) {
            break;
        }
        address = unicast ? unicast_address(random) : multicast_address(random);
    }
    return address;
}

Address accepted_address(Random& random, const Settings& settings) {
    const std::uint64_t kind = random.below(10);
    if (kind < 3 && !settings.unicast.empty()) {
        return random.pick(std::span{settings.unicast});
    }
    if (kind < 6 && !settings.multicast.empty()) {
        return random.pick(std::span{settings.multicast});
    }
    if (kind == 6) {
        return {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    }
    return settings.mac;
}

Address any_address(Random& random) {
    return random.percent(50) ? unicast_address(random) : multicast_address(random);
}

/// The destination for this aim.
Address destination(Random& random, Aim aim, const Settings& settings) {
    switch (aim) {
        case Aim::mode:
            return refused_address(random, settings);
        case Aim::any:
            return any_address(random);
        case Aim::length:
        case Aim::vlan:
        case Aim::accept:
            break;
    }
    return accepted_address(random, settings);
}

std::uint32_t refused_vlan(Random& random, const Settings& settings) {
    std::uint32_t identifier = vlan_identifier(random);
    while (settings.vlans.contains(identifier)) {
        identifier = (identifier + 1) & 0xFFFU;
    }
    return identifier;
}

std::uint32_t accepted_vlan(Random& random, const Settings& settings) {
    const std::uint64_t place = random.below(settings.vlans.size());
    return *std::next(settings.vlans.begin(), static_cast<std::ptrdiff_t>(place));
}

std::uint64_t refused_length(Random& random) {
    constexpr std::array<std::uint64_t, 8> kLengths = {0,     1,     kShortest - 1, kLongest + 1,
                                                       1'522, 2'000, 9'000,         65'535};
    if (random.percent(50)) {
        return random.pick(kLengths);
    }
    return random.percent(80) ? random.below(kShortest) : random.between(kLongest + 1, 3'000);
}

/// Mostly the length of the packet itself. Otherwise padding, or a cut anywhere.
std::uint64_t accepted_length(Random& random, std::uint64_t packet) {
    constexpr std::array<std::uint64_t, 6> kLengths = {kShortest, 17, 18, 60, 64, kLongest};
    const std::uint64_t kind = random.below(10);
    if (kind == 0) {
        return random.pick(kLengths);
    }
    if (kind == 1) {
        return random.between(kShortest, kLongest);
    }
    if (kind == 2) {
        return random.between(kShortest, packet);
    }
    return packet;
}

}  // namespace

ByteString frame_bytes(Random& random, Aim aim, const Settings& settings) {
    ByteString bytes;
    put_address(bytes, destination(random, aim, settings));
    put_address(bytes, unicast_address(random));
    std::optional<std::uint32_t> identifier;
    if (aim == Aim::any) {
        identifier = random.percent(50) ? std::optional{vlan_identifier(random)} : std::nullopt;
    } else if (aim == Aim::vlan ||
               (aim == Aim::accept && settings.vlans.empty() && random.percent(5))) {
        identifier = refused_vlan(random, settings);
    } else if (aim == Aim::accept && !settings.vlans.empty() && random.percent(40)) {
        identifier = accepted_vlan(random, settings);
    }
    if (identifier) {
        put16(bytes, kTagType);
        // Priority and the drop bit are not part of the identifier.
        put16(bytes, (random.below(16) << 12U) | *identifier);
    }
    put_packet(random, bytes);
    std::uint64_t length = 0;
    if (aim == Aim::length) {
        length = refused_length(random);
    } else if (aim == Aim::accept || aim == Aim::any) {
        length = accepted_length(random, bytes.size());
    } else {
        // Long enough for a tag.
        length = std::max<std::uint64_t>(accepted_length(random, bytes.size()), 18);
    }
    bytes.resize(length);
    return bytes;
}

}  // namespace nic::random
