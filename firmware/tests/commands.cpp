#include "firmware/tests/commands.hpp"

void append16(Command& command, std::uint32_t value) {
    command.push_back(static_cast<std::uint8_t>(value));
    command.push_back(static_cast<std::uint8_t>(value >> 8U));
}

void append32(Command& command, std::uint32_t value) {
    append16(command, value);
    append16(command, value >> 16U);
}

namespace {

Command with_number(Command command, std::uint32_t value) {
    append16(command, value);
    return command;
}

Command coalescing(Command command, std::uint32_t max_packets, std::uint32_t max_usecs) {
    append32(command, max_packets);
    append32(command, max_usecs);
    return command;
}

void append_list(Command& command, std::uint8_t kind, std::uint32_t count) {
    append32(command, count);
    for (std::uint32_t entry = 0; entry < count; entry++) {
        for (std::uint32_t byte = 0; byte < 6; byte++) {
            command.push_back(address_byte(kind, entry, byte));
        }
    }
}

}  // namespace

Command promisc(std::uint8_t value) { return {0, 0, value}; }
Command allmulti(std::uint8_t value) { return {0, 1, value}; }
Command vlan_add(std::uint32_t identifier) { return with_number({2, 0}, identifier); }
Command vlan_del(std::uint32_t identifier) { return with_number({2, 1}, identifier); }
Command vq_pairs(std::uint32_t count) { return with_number({4, 0}, count); }

Command mac_addr(std::span<const std::uint8_t, 6> address) {
    Command command = {1, 1};
    command.append_range(address);
    return command;
}

Command coal_tx(std::uint32_t max_packets, std::uint32_t max_usecs) {
    return coalescing({6, 0}, max_packets, max_usecs);
}

Command coal_rx(std::uint32_t max_packets, std::uint32_t max_usecs) {
    return coalescing({6, 1}, max_packets, max_usecs);
}

std::uint8_t address_byte(std::uint8_t kind, std::uint32_t entry, std::uint32_t byte) {
    switch (byte) {
        case 0:
            return kind;
        case 1:
            return static_cast<std::uint8_t>(entry >> 8U);
        case 2:
            return static_cast<std::uint8_t>(entry);
        default:
            return static_cast<std::uint8_t>((0x40 * byte) + entry);
    }
}

Command mac_table(std::uint32_t unicast, std::uint32_t multicast) {
    Command command = {1, 0};
    append_list(command, unicast_kind, unicast);
    append_list(command, multicast_kind, multicast);
    return command;
}

Command rss_config(const Rss& fields) {
    Command command = {4, 1};
    append32(command, fields.hash_types);
    append16(command, fields.mask);
    append16(command, fields.unclassified);
    for (const std::uint32_t entry : fields.table) {
        append16(command, entry);
    }
    append16(command, fields.max_tx_vq);
    command.push_back(fields.key_length);
    for (std::uint32_t byte = 0; byte < fields.key_bytes; byte++) {
        command.push_back(static_cast<std::uint8_t>(0x80 + byte));
    }
    return command;
}

Rss rss_table(std::uint32_t size, std::uint32_t pairs) {
    Rss fields{.mask = size - 1, .unclassified = pairs - 1, .table = {}, .max_tx_vq = pairs};
    for (std::uint32_t entry = 0; entry < size; entry++) {
        fields.table.push_back((pairs - 1 + entry) % pairs);
    }
    return fields;
}
