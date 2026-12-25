#include <stdint.h>

#include "interface/firmware_port.h"
#include "interface/firmware_units.h"
#include "interface/settings.h"

/* Functions to try the bounded checks on. FAULT names the one thing that is wrong with
 * them, and SOUND is none. The firmware has its own functions and never uses these. */

enum fault : uint32_t {
    SOUND,
    LENGTH_IN_32_BITS,
    LENGTH_WITHOUT_COUNTS,
    LARGEST_TX_LIMITS_ENTRIES,
    MASK_IN_16_BITS,
    ENTRY_CUT_TO_8_BITS,
    TRUNCATED_WITHOUT_FEATURE,
    CONTROL_QUEUE_NOT_CHECKED,
    STALE_SECOND_COUNT,
    READS_BEHIND_COPY,
    ONE_ROUND_TOO_MANY,
    WHOLE_MODE_WORD,
    ADDRESS_FROM_HIGHEST_BYTE,
    VLAN_WORD_REPLACED,
    VLAN_ADDED_AGAIN,
    RSS_STAYS_ON,
    RSS_TURNS_ON_WITHOUT_TYPES,
    KEY_AT_FIXED_PLACE,
    ALL_PAIRS_OF_WINDOW,
    OTHER_DIRECTION,
};

#ifndef FAULT
#define FAULT SOUND
#endif

enum : uint32_t { COPY = 312, KEY = 40, LONGEST_TABLE = 128, STATUS_OK = 0, STATUS_ERR = 1 };
enum : uint32_t { CTRL_VQ = 17 };

static uint32_t half_at(const uint8_t* bytes, uint32_t place) {
    return bytes[place] | ((uint32_t)bytes[place + 1] << 8);
}

static uint32_t word_at(const uint8_t* bytes, uint32_t place) {
    return half_at(bytes, place) | (half_at(bytes, place + 2) << 16);
}

bool ctrl_mac_table_fits(uint32_t unicast, uint32_t multicast, uint32_t data_length) {
    if (FAULT == LENGTH_IN_32_BITS) {
        return data_length == 8 + (6 * (unicast + multicast));
    }
    if (FAULT == LENGTH_WITHOUT_COUNTS) {
        return data_length >= 8 && data_length % 6 == 2;
    }
    if (data_length < 8 || (data_length - 8) % 6 != 0) {
        return false;
    }
    const uint32_t entries = (data_length - 8) / 6;
    return unicast <= entries && multicast == entries - unicast;
}

static bool mac_table_is_valid(const uint8_t* data, uint32_t size) {
    if (size < 8) {
        return false;
    }
    const uint32_t unicast = word_at(data, 0);
    const uint32_t most = (size - 8) / 6;
    if (unicast > most) {
        if (FAULT != STALE_SECOND_COUNT || unicast > (COPY - 10) / 6) {
            return false;
        }
        return word_at(data, 4 + (6 * unicast)) == 0;
    }
    return ctrl_mac_table_fits(unicast, word_at(data, 4 + (6 * unicast)), size);
}

static bool rss_is_valid(const uint8_t* data, uint32_t size, uint32_t pairs) {
    if (size < 11) {
        return false;
    }
    const uint32_t mask = half_at(data, 4);
    if (word_at(data, 0) > 0x3F || half_at(data, 6) >= pairs) {
        return false;
    }
    const uint32_t entries = FAULT == MASK_IN_16_BITS ? (mask + 1) & 0xFFFF : mask + 1;
    if (entries > LONGEST_TABLE || (entries & mask) != 0) {
        return false;
    }
    const uint32_t behind = 8 + (2 * entries);
    if (FAULT == READS_BEHIND_COPY && size > KEY && data[size - KEY - 1] != KEY) {
        return false;
    }
    if (size != behind + 3 + KEY) {
        return false;
    }
    const uint32_t largest_tx = half_at(data, behind);
    const uint32_t limit = FAULT == LARGEST_TX_LIMITS_ENTRIES ? largest_tx : pairs;
    for (uint32_t entry = 0; entry < entries; ++entry) {
        const uint32_t pair = half_at(data, 8 + (2 * entry));
        if ((FAULT == ENTRY_CUT_TO_8_BITS ? pair & 0xFF : pair) >= limit) {
            return false;
        }
    }
    return largest_tx >= 1 && largest_tx <= pairs && data[behind + 2] == KEY;
}

static uint32_t feature_bit(const uint8_t* command) {
    enum : uint32_t { NONE = 64, CTRL_RX = 18, VLAN = 19, MQ = 22, MAC = 23, COAL = 53, RSS = 60 };
    if (command[1] > 1) {
        return NONE;
    }
    const bool second = command[1] == 1;
    switch (command[0]) {
        case 0:
            return CTRL_RX;
        case 1:
            return second ? MAC : CTRL_RX;
        case 2:
            return VLAN;
        case 4:
            return second ? RSS : MQ;
        case 6:
            return COAL;
        default:
            return NONE;
    }
}

uint32_t ctrl_validate(const uint8_t* command, uint32_t length, bool truncated, uint64_t features,
                       uint32_t pairs) {
    const uint8_t* const data = command + 2;
    const uint32_t size = length - 2;
    const uint32_t bit = feature_bit(command);
    const bool mac_table = command[0] == 1 && command[1] == 0;
    if (truncated && mac_table && FAULT == TRUNCATED_WITHOUT_FEATURE) {
        return STATUS_OK;
    }
    if (bit > 63 || (features >> bit & 1) == 0) {
        return STATUS_ERR;
    }
    if (FAULT != CONTROL_QUEUE_NOT_CHECKED && (features >> CTRL_VQ & 1) == 0) {
        return STATUS_ERR;
    }
    if (truncated) {
        return mac_table ? STATUS_OK : STATUS_ERR;
    }
    bool valid = false;
    switch (command[0]) {
        case 0:
            valid = size == 1 && data[0] <= 1;
            break;
        case 1:
            valid = mac_table ? mac_table_is_valid(data, size) : size == 6 && (data[0] & 1) == 0;
            break;
        case 2:
            valid = size == 2 && half_at(data, 0) < 4096;
            break;
        case 4:
            valid = command[1] == 1
                        ? rss_is_valid(data, size, pairs)
                        : size == 2 && half_at(data, 0) >= 1 && half_at(data, 0) <= pairs;
            break;
        default:
            valid = size == 8;
            break;
    }
    return valid ? STATUS_OK : STATUS_ERR;
}

static uint32_t read_setting(uint32_t offset) { return device_read32(SETTINGS_BASE + offset); }

static void write_setting(uint32_t offset, uint32_t value) {
    device_write32(SETTINGS_BASE + offset, value);
}

static void edit_mode(uint32_t bit, bool on) {
    const uint32_t others = FAULT == WHOLE_MODE_WORD ? 0 : read_setting(SET_RX_MODE) & ~bit;
    write_setting(SET_RX_MODE, others | (on ? bit : 0));
}

static void edit_vlan(uint32_t vlan, bool member) {
    const uint32_t offset = SET_VLAN + (vlan / 32 * 4);
    const uint32_t bit = 1U << (vlan % 32);
    const uint32_t before = FAULT == VLAN_WORD_REPLACED ? 0 : read_setting(offset);
    write_setting(offset, member || FAULT == VLAN_ADDED_AGAIN ? before | bit : before & ~bit);
}

static void edit_rss(const uint8_t* data) {
    const uint32_t mask = half_at(data, 4);
    const uint32_t entries = mask + 1;
    if (FAULT != RSS_TURNS_ON_WITHOUT_TYPES) {
        write_setting(SET_HASH_TYPES, word_at(data, 0));
    }
    for (uint32_t entry = 0; entry < entries; entry += 4) {
        uint32_t value = 0;
        for (uint32_t byte = 0; byte < 4 && entry + byte < entries; ++byte) {
            value |= (uint32_t)data[8 + (2 * (entry + byte))] << (8 * byte);
        }
        write_setting(SET_RSS_TABLE + entry, value);
    }
    const uint32_t key = 8 + (2 * (FAULT == KEY_AT_FIXED_PLACE ? LONGEST_TABLE : entries)) + 3;
    for (uint32_t place = 0; place < KEY; place += 4) {
        write_setting(SET_RSS_KEY + place, word_at(data, key + place));
    }
    write_setting(SET_RSS, 1 | (mask << 8) | (half_at(data, 6) << 16));
}

static void edit_coalescing(const uint8_t* data, uint32_t first, uint32_t pairs) {
    const uint32_t end = 2 * (FAULT == ALL_PAIRS_OF_WINDOW ? 4 : pairs);
    for (uint32_t queue = FAULT == OTHER_DIRECTION ? 1 - first : first; queue < end; queue += 2) {
        const uint32_t place = SET_COALESCING + (queue * SET_COALESCING_STRIDE);
        write_setting(place + SET_MAX_PACKETS, word_at(data, 0));
        write_setting(place + SET_MAX_USECS, word_at(data, 4));
    }
}

void settings_edit(const uint8_t* command, uint32_t length, uint32_t pairs) {
    const uint8_t* const data = command + 2;
    if (FAULT == ONE_ROUND_TOO_MANY) {
        uint32_t sum = 0;
        for (uint32_t i = 0; i <= COPY; ++i) {
            sum += i;
        }
        (void)sum;
    }
    (void)length;
    switch (command[0]) {
        case 0:
            edit_mode(command[1] == 0 ? 1 : 2, data[0] == 1);
            break;
        case 1:
            if (FAULT == ADDRESS_FROM_HIGHEST_BYTE) {
                write_setting(SET_MAC_LOW, word_at(data, 2));
                write_setting(SET_MAC_HIGH, half_at(data, 0));
            } else {
                write_setting(SET_MAC_LOW, word_at(data, 0));
                write_setting(SET_MAC_HIGH, half_at(data, 4));
            }
            break;
        case 2:
            edit_vlan(half_at(data, 0), command[1] == 0);
            break;
        case 4:
            if (command[1] == 1) {
                edit_rss(data);
            } else {
                write_setting(SET_PAIRS, half_at(data, 0));
                if (FAULT != RSS_STAYS_ON) {
                    write_setting(SET_RSS, 0);
                }
            }
            break;
        default:
            edit_coalescing(data, command[1] == 0 ? 1 : 0, pairs);
            break;
    }
}
