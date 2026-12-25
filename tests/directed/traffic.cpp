#include "traffic.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace directed {
namespace {

constexpr std::string_view kSource = "02 00 00 00 00 99";

std::uint8_t byte_of(std::uint32_t value, std::uint32_t index) {
    return static_cast<std::uint8_t>((value >> (8U * index)) & 0xFFU);
}

/// Lowest byte first.
Bytes number(std::uint32_t value, std::uint32_t size) {
    Bytes bytes;
    for (std::uint32_t i = 0; i < size; ++i) {
        bytes.push_back(byte_of(value, i));
    }
    return bytes;
}

Bytes bytes_of(const Address& address) { return {address.begin(), address.end()}; }

Address entry(Address base, std::uint32_t last) {
    base[4] = byte_of(last, 1);
    base[5] = byte_of(last, 0);
    return base;
}

/// Source and destination address, then both ports.
Bytes ends_of(Flow flow) {
    switch (flow) {
        case Flow::f1:
            return from_hex("42 09 95 bb a1 8e 64 50 0a ea 06 e6");
        case Flow::f2:
            return from_hex("c7 5c 6f 02 41 45 8c 53 37 96 12 83");
        case Flow::f3:
            return from_hex("26 1b cd 1e d1 8e a3 06 bc 64 08 a9");
        case Flow::f4:
            return from_hex("99 27 a3 bf ca bc 7f 02 ac db 05 17");
        case Flow::f6:
            break;
    }
    return from_hex(
        "3f fe 25 01 02 00 1f ff 00 00 00 00 00 00 00 07"
        "3f fe 25 01 02 00 00 03 00 00 00 00 00 00 00 01 0a ea 06 e6");
}

void append(Bytes& bytes, const Bytes& part) {
    bytes.insert(bytes.end(), part.begin(), part.end());
}

}  // namespace

Bytes from_hex(std::string_view text) {
    const auto digit = [](char c) {
        return static_cast<std::uint32_t>(c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10);
    };
    Bytes bytes;
    std::vector<char> digits;
    std::ranges::copy_if(text, std::back_inserter(digits), [](char c) { return c != ' '; });
    for (std::size_t i = 0; i + 1 < digits.size(); i += 2) {
        bytes.push_back(static_cast<std::uint8_t>((digit(digits[i]) << 4U) | digit(digits[i + 1])));
    }
    return bytes;
}

Bytes joined(std::initializer_list<Bytes> parts) {
    Bytes bytes;
    for (const Bytes& part : parts) {
        append(bytes, part);
    }
    return bytes;
}

Bytes zeros(std::size_t count) {
    Bytes bytes;
    bytes.resize(count);
    return bytes;
}

Address unicast(std::uint32_t index) { return entry(kA, 0x4455 + index); }

Address multicast(std::uint32_t index) {
    return entry({0x01, 0x00, 0x5E, 0x00, 0x00, 0x00}, 1 + index);
}

Bytes set_promiscuous(std::uint8_t value) { return {0, 0, value}; }
Bytes set_all_multicast(std::uint8_t value) { return {0, 1, value}; }

Bytes worked_example() {
    return from_hex(
        "01 00 01 00 00 00 02 11 22 33 44 55 02 00 00 00 33 33 00 00 00 01 01 00 5e 00 00 01");
}

Bytes mac_table(const std::vector<Address>& unicast, const std::vector<Address>& multicast) {
    Bytes bytes = {1, 0};
    for (const auto* list : {&unicast, &multicast}) {
        append(bytes, number(static_cast<std::uint32_t>(list->size()), 4));
        for (const Address& address : *list) {
            bytes.insert(bytes.end(), address.begin(), address.end());
        }
    }
    return bytes;
}

Bytes mac_table(std::uint32_t unicast_count, std::uint32_t multicast_count) {
    std::vector<Address> first;
    std::vector<Address> second;
    first.reserve(unicast_count);
    second.reserve(multicast_count);
    for (std::uint32_t i = 0; i < unicast_count; ++i) {
        first.push_back(unicast(i));
    }
    for (std::uint32_t i = 0; i < multicast_count; ++i) {
        second.push_back(multicast(i));
    }
    return mac_table(first, second);
}

Bytes set_address(const Address& address) { return joined({{1, 1}, bytes_of(address)}); }
Bytes add_vlan(std::uint16_t identifier) { return joined({{2, 0}, number(identifier, 2)}); }
Bytes delete_vlan(std::uint16_t identifier) { return joined({{2, 1}, number(identifier, 2)}); }
Bytes set_pairs(std::uint16_t pairs) { return joined({{4, 0}, number(pairs, 2)}); }

Bytes coalesce_tx(std::uint32_t packets, std::uint32_t usecs) {
    return joined({{6, 0}, number(packets, 4), number(usecs, 4)});
}

Bytes coalesce_rx(std::uint32_t packets, std::uint32_t usecs) {
    return joined({{6, 1}, number(packets, 4), number(usecs, 4)});
}

Bytes RssCommand::example_key() {
    return from_hex(
        "6d 5a 56 da 25 5b 0e c2 41 67 25 3d 43 a3 8f b0 d0 ca 2b cb"
        "ae 7b 30 b4 77 cb 2d a3 80 30 f2 0c 6a 42 b7 3b be ac 01 fa");
}

Bytes rss_config(const RssCommand& fields) {
    Bytes bytes = joined(
        {{4, 1}, number(fields.types, 4), number(fields.mask, 2), number(fields.unclassified, 2)});
    const std::uint32_t entries = fields.entries >= 0 ? static_cast<std::uint32_t>(fields.entries)
                                                      : std::uint32_t{fields.mask} + 1;
    for (std::uint32_t i = 0; i < entries; ++i) {
        append(bytes, number(fields.entry(i), 2));
    }
    append(bytes, number(fields.max_tx, 2));
    bytes.push_back(static_cast<std::uint8_t>(fields.key.size()));
    append(bytes, fields.key);
    return bytes;
}

RssCommand wide_table() {
    RssCommand fields;
    fields.unclassified = 1;
    fields.entry = [](std::uint32_t i) { return (i / 8) % 4; };
    return fields;
}

Bytes counting_key() {
    Bytes key;
    for (std::uint8_t value = 1; value <= 40; ++value) {
        key.push_back(value);
    }
    return key;
}

Bytes without_last_byte(Bytes bytes) {
    bytes.pop_back();
    return bytes;
}

Bytes with(Bytes bytes, std::size_t offset, std::initializer_list<std::uint8_t> part) {
    for (const std::uint8_t value : part) {
        bytes.at(offset++) = value;
    }
    return bytes;
}

Bytes cut_to(Bytes bytes, std::size_t size) {
    bytes.resize(size);
    return bytes;
}

Bytes packet(Flow flow, std::uint8_t protocol) {
    const bool six = flow == Flow::f6;
    const Bytes ends = ends_of(flow);
    // From the total length or the payload length on up to the addresses.
    const Bytes header =
        six ? with(from_hex("86 dd 60 00 00 00 00 14 06 40"), 8, {protocol})
            : with(from_hex("08 00 45 00 00 28 00 01 00 00 40 06 00 00"), 11, {protocol});
    const Bytes tcp = from_hex("00 00 00 00 00 00 00 00 50 02 ff ff 00 00 00 00");
    const Bytes udp = joined({from_hex("00 14 00 00"), zeros(12)});
    Bytes frame = raw_frame(kFactory, joined({header, ends, protocol == kUdp ? udp : tcp}));
    return six ? frame : cut_to(std::move(frame), 60);
}

Bytes exchanged_f1() {
    return with(packet(Flow::f1), 26,
                {0xA1, 0x8E, 0x64, 0x50, 0x42, 0x09, 0x95, 0xBB, 0x06, 0xE6, 0x0A, 0xEA});
}

Bytes to(const Address& destination, Bytes frame) {
    std::ranges::copy(destination, frame.begin());
    return frame;
}

Bytes tagged(Bytes frame, std::uint16_t control) {
    const Bytes tag = {0x81, 0x00, byte_of(control, 1), byte_of(control, 0)};
    frame.insert(frame.begin() + 12, tag.begin(), tag.end());
    return frame;
}

Bytes raw_frame(const Address& destination, const Bytes& rest) {
    return joined({bytes_of(destination), from_hex(kSource), rest});
}

Bytes with_options(Bytes frame) {
    const Bytes options = {1, 1, 1, 1};
    frame = with(std::move(frame), 14, {0x46, 0, 0, 44});
    frame.insert(frame.begin() + 34, options.begin(), options.end());
    return frame;
}

Bytes with_hop_by_hop(Bytes frame) {
    const Bytes header = from_hex("06 00 01 04 00 00 00 00");
    frame = with(std::move(frame), 18, {0, 28, 0});
    frame.insert(frame.begin() + 54, header.begin(), header.end());
    return frame;
}

std::vector<HeaderCase> header_cases() {
    const Bytes t = packet(Flow::f3);
    const Bytes x = packet(Flow::f6);
    const Bytes longer = with(t, 14, {0x4B, 0, 0, 44});
    std::vector<HeaderCase> cases = {
        {"F3 as it is", t, 3},
        {"F6 as it is", x, 3},
        {"IPv4 version 3", with(t, 14, {0x35}), 1},
        {"IPv4 version 5", with(t, 14, {0x55}), 1},
        {"IPv4 version 6", with(t, 14, {0x65}), 1},
        {"IPv4 version 0", with(t, 14, {0x05}), 1},
        {"IPv4 version 12", with(t, 14, {0xC5}), 1},
        {"IPv6 version 5", with(x, 14, {0x50}), 1},
        {"IPv6 version 4", with(x, 14, {0x40}), 1},
        {"IPv6 version 7", with(x, 14, {0x70}), 1},
        {"IPv6 version 2", with(x, 14, {0x20}), 1},
        {"IPv6 version 14", with(x, 14, {0xE0}), 1},
        {"IPv6 with a traffic class", with(x, 14, {0x6F}), 3},
        {"header length 16", with(t, 14, {0x44}), 1},
        {"header length 44 in 58 bytes", cut_to(longer, 58), 2},
        {"header length 44 in 57 bytes", cut_to(longer, 57), 1},
        {"header length 44 and ports",
         with(cut_to(with(longer, 17, {48}), 62), 58, {0xBC, 0x64, 0x08, 0xA9}), 3},
        {"total length 19", with(t, 17, {19}), 1},
        {"total length 20", with(t, 17, {20}), 2},
        {"total length 23", with(t, 17, {23}), 2},
        {"total length 24", with(t, 17, {24}), 3},
        {"total length 275", with(t, 16, {1, 19}), 3},
        {"IPv4 in 33 bytes", cut_to(t, 33), 1},
        {"IPv4 in 34 bytes", cut_to(t, 34), 2},
        {"IPv4 in 37 bytes", cut_to(t, 37), 2},
        {"IPv4 in 38 bytes", cut_to(t, 38), 3},
        {"do not fragment", with(t, 20, {0x40, 0}), 3},
        {"reserved flag", with(t, 20, {0x80, 0}), 3},
        {"more fragments", with(t, 20, {0x20, 0}), 2},
        {"fragment offset 1", with(t, 20, {0, 1}), 2},
        {"fragment offset 4096", with(t, 20, {0x10, 0}), 2},
        {"largest fragment offset", with(t, 20, {0x1F, 0xFF}), 2},
        {"payload length 0", with(x, 19, {0}), 2},
        {"payload length 3", with(x, 19, {3}), 2},
        {"payload length 4", with(x, 19, {4}), 3},
        {"payload length 40", with(x, 19, {40}), 3},
        {"payload length 256", with(x, 18, {1, 0}), 3},
        {"IPv6 in 53 bytes", cut_to(x, 53), 1},
        {"IPv6 in 54 bytes", cut_to(x, 54), 2},
        {"IPv6 in 57 bytes", cut_to(x, 57), 2},
        {"IPv6 in 58 bytes", cut_to(x, 58), 3},
        {"next header 0", with(x, 20, {0}), 2},
        {"next header 44", with(x, 20, {44}), 2},
        {"IPv4 with the type of IPv6", with(t, 12, {0x86, 0xDD}), 1},
        {"IPv6 with the type of IPv4", with(x, 12, {8, 0}), 1},
        {"IPv4 with the type of ARP", with(t, 12, {8, 6}), 1},
        {"tag of type 88 a8", with(tagged(t, 5), 12, {0x88, 0xA8}), 1},
        {"one tag", tagged(t, 5), 3},
        {"two tags", tagged(tagged(t, 5), 5), 1}};
    for (const std::uint8_t protocol : Bytes{5, 6, 7, 16, 17, 18}) {
        const std::uint32_t pair = protocol == kTcp || protocol == kUdp ? 3 : 2;
        const std::string name = "protocol " + std::to_string(protocol);
        cases.push_back({"IPv4 " + name, with(t, 23, {protocol}), pair});
        cases.push_back({"IPv6 " + name, with(x, 20, {protocol}), pair});
    }
    return cases;
}

Bytes plain_frame(const Address& destination) { return raw_frame(destination, zeros(48)); }

}  // namespace directed
