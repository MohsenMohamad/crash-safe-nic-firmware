#include "firmware/settings.h"

#include "firmware/hal.h"
#include "interface/registers.h"
#include "interface/settings.h"

/* Values of TBL_CTL. */
enum : uint32_t {
    TABLE_BEGIN = 1,
    TABLE_COMMIT = 2,
    TABLE_DEFAULTS = 3,
};

/* Bits of SET_RX_MODE. */
enum : uint32_t {
    MODE_PROMISCUOUS = 1U << 0U,
    MODE_ALL_MULTICAST = 1U << 1U,
    MODE_UNICAST_OVERFLOW = 1U << 2U,
    MODE_MULTICAST_OVERFLOW = 1U << 3U,
};

enum : uint32_t {
    WORD_SIZE = 4,
    VLANS_PER_WORD = 32,
    RSS_ON = 1U << 0U, /* SET_RSS */
};

uint32_t settings_field16(const uint8_t* command, uint32_t offset) {
    return command[offset] | ((uint32_t)command[offset + 1U] << 8U);
}

uint32_t settings_field32(const uint8_t* command, uint32_t offset) {
    return settings_field16(command, offset) | (settings_field16(command, offset + 2U) << 16U);
}

void settings_begin(void) { hal_write(REG_TBL_CTL, TABLE_BEGIN); }

void settings_fill_defaults(void) { hal_write(REG_TBL_CTL, TABLE_DEFAULTS); }

void settings_commit(void) { hal_write(REG_TBL_CTL, TABLE_COMMIT); }

static void set_bits(uint32_t offset, uint32_t bits, bool on) {
    uint32_t word = hal_read_settings(offset) & ~bits;
    if (on) {
        word |= bits;
    }
    hal_write_settings(offset, word);
}

/* A MAC address fills two words, in the filter tables and as the own address. */
static void write_address(uint32_t offset, const uint8_t* bytes) {
    hal_write_settings(offset, settings_field32(bytes, 0));
    hal_write_settings(offset + WORD_SIZE, settings_field16(bytes, 4));
}

/* `identifier` is at most 4095. */
static void set_vlan(uint32_t identifier, bool on) {
    const uint32_t word = identifier / VLANS_PER_WORD;
    set_bits(SET_VLAN + (word * WORD_SIZE), 1U << (identifier % VLANS_PER_WORD), on);
}

static void set_pairs(uint32_t count) {
    hal_write_settings(SET_PAIRS, count);
    /* CTL-16. The other RSS fields have no meaning while RSS is off. */
    hal_write_settings(SET_RSS, 0);
}

/* CTL-20. The pair count is not touched. */
static void set_rss(const uint8_t* command, uint32_t length) {
    const uint32_t mask = settings_field16(command, FIELD_MASK);
    const uint32_t unclassified = settings_field16(command, FIELD_UNCLASSIFIED);
    hal_write_settings(SET_RSS, RSS_ON | (mask << 8U) | (unclassified << 16U));
    hal_write_settings(SET_HASH_TYPES, settings_field32(command, FIELD_HASH_TYPES));
    /* The key ends the command. */
    const uint32_t key = length - SETTINGS_KEY_SIZE;
    for (uint32_t offset = 0; offset < SETTINGS_KEY_SIZE; offset += WORD_SIZE) {
        hal_write_settings(SET_RSS_KEY + offset, settings_field32(command, key + offset));
    }
    /* An entry has two bytes in the command and one in the bank. Bytes above the mask
     * have no meaning and become 0. */
    for (uint32_t entry = 0; entry <= mask; entry += WORD_SIZE) {
        uint32_t word = 0;
        for (uint32_t byte = 0; (byte < WORD_SIZE) && ((entry + byte) <= mask); byte++) {
            word |= settings_field16(command, FIELD_TABLE + (2U * (entry + byte))) << (8U * byte);
        }
        hal_write_settings(SET_RSS_TABLE + entry, word);
    }
}

/* COA-04: every queue of one direction, also those of pairs that are not in use. */
static void set_coalescing(const uint8_t* command, uint32_t first_queue, uint32_t pairs) {
    const uint32_t max_packets = settings_field32(command, FIELD_MAX_PACKETS);
    const uint32_t max_usecs = settings_field32(command, FIELD_MAX_USECS);
    for (uint32_t pair = 0; pair < pairs; pair++) {
        const uint32_t queue = (2U * pair) + first_queue;
        const uint32_t base = SET_COALESCING + (queue * SET_COALESCING_STRIDE);
        hal_write_settings(base + SET_MAX_PACKETS, max_packets);
        hal_write_settings(base + SET_MAX_USECS, max_usecs);
    }
}

void settings_edit(const uint8_t* command, uint32_t length, uint32_t pairs) {
    switch (((uint32_t)command[0] << 8U) | command[1]) {
        case COMMAND_PROMISC:
            set_bits(SET_RX_MODE, MODE_PROMISCUOUS, command[FIELD_VALUE] != 0U);
            break;
        case COMMAND_ALLMULTI:
            set_bits(SET_RX_MODE, MODE_ALL_MULTICAST, command[FIELD_VALUE] != 0U);
            break;
        case COMMAND_MAC_ADDR_SET:
            write_address(SET_MAC_LOW, &command[FIELD_VALUE]);
            break;
        case COMMAND_VLAN_ADD:
            set_vlan(settings_field16(command, FIELD_VALUE), true);
            break;
        case COMMAND_VLAN_DEL:
            set_vlan(settings_field16(command, FIELD_VALUE), false);
            break;
        case COMMAND_VQ_PAIRS_SET:
            set_pairs(settings_field16(command, FIELD_VALUE));
            break;
        case COMMAND_RSS_CONFIG:
            set_rss(command, length);
            break;
        case COMMAND_COAL_TX_SET:
            set_coalescing(command, 1, pairs);
            break;
        case COMMAND_COAL_RX_SET:
            set_coalescing(command, 0, pairs);
            break;
        default: /* Validation lets nothing else through. */
            break;
    }
}

/* Stores one list, or none of it if it does not fit. Returns whether it fits. */
static bool replace_list(const uint8_t* command, const struct settings_list* list, uint32_t size,
                         uint32_t count_offset, uint32_t table_offset) {
    const uint32_t count = (list->count <= size) ? list->count : 0U;
    hal_write_settings(count_offset, count);
    for (uint32_t entry = 0; entry < count; entry++) {
        write_address(table_offset + (entry * SET_FILTER_STRIDE),
                      &command[list->entries + (entry * SETTINGS_ADDRESS_SIZE)]);
    }
    return list->count <= size;
}

void settings_replace_filters(const struct settings_sizes* sizes, const uint8_t* command,
                              const struct settings_list* unicast,
                              const struct settings_list* multicast) {
    const bool unicast_fits =
        replace_list(command, unicast, sizes->unicast, SET_UNICAST_COUNT, SET_UNICAST);
    const bool multicast_fits =
        replace_list(command, multicast, sizes->multicast, SET_MULTICAST_COUNT, SET_MULTICAST);
    uint32_t mode = hal_read_settings(SET_RX_MODE);
    mode &= ~(MODE_UNICAST_OVERFLOW | MODE_MULTICAST_OVERFLOW);
    if (!unicast_fits) {
        mode |= MODE_UNICAST_OVERFLOW;
    }
    if (!multicast_fits) {
        mode |= MODE_MULTICAST_OVERFLOW;
    }
    hal_write_settings(SET_RX_MODE, mode);
}
