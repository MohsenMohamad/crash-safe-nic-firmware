#include <stdint.h>

#include "interface/firmware_port.h"
#include "interface/firmware_units.h"
#include "interface/settings.h"
#include "tests/cbmc/cbmc.h"

/* settings_edit, for every valid command of one kind and any old bank. COMMAND is the
 * class and the command in one number, as in the table below.
 *
 * The check follows one word at an address that is left open, so the result holds for
 * each word of the bank. The stub also holds the words that decide which others are
 * settings. Any other word reads as any value, a new one each time. */

enum : uint32_t { COPY = 312, DATA = 2, KEY = 40, LONGEST_TABLE = 128, MAX_PAIRS = 4 };
enum : uint32_t { MOST_UNICAST = 16, MOST_MULTICAST = 32, FILTER_WORDS = 2, VLAN_BYTES = 512 };
enum : uint32_t { RSS_ON = 1 };
enum : uint32_t {
    PROMISC = 0x0000,
    ALLMULTI = 0x0001,
    MAC_ADDR_SET = 0x0101,
    VLAN_ADD = 0x0200,
    VLAN_DEL = 0x0201,
    VQ_PAIRS_SET = 0x0400,
    RSS_CONFIG = 0x0401,
    COAL_TX_SET = 0x0600,
    COAL_RX_SET = 0x0601,
};

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the seam to the device
// has no argument for the state behind it.
static uint8_t command[COPY];
static uint32_t pairs;
static uint32_t unicast_capacity;
static uint32_t multicast_capacity;

/* The bank. If `followed` is one of the last three, `followed_value` is not used. */
static uint32_t followed;
static uint32_t followed_value;
static uint32_t rss;
static uint32_t unicast_count;
static uint32_t multicast_count;
static uint32_t any_word;
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

static uint32_t half(uint32_t place) {
    return command[place] | ((uint32_t)command[place + 1] << 8);
}

static uint32_t word(uint32_t place) { return half(place) | (half(place + 2) << 16); }

static bool within(uint32_t offset, uint32_t first, uint32_t bytes) {
    return offset >= first && offset < first + bytes;
}

static bool listed(uint32_t offset) {
    return offset % 4 == 0 &&
           (within(offset, SET_RX_MODE, SET_RSS_KEY + KEY) ||
            within(offset, SET_COALESCING, 2 * pairs * SET_COALESCING_STRIDE) ||
            within(offset, SET_RSS_TABLE, LONGEST_TABLE) || within(offset, SET_VLAN, VLAN_BYTES) ||
            within(offset, SET_UNICAST, unicast_capacity * SET_FILTER_STRIDE) ||
            within(offset, SET_MULTICAST, multicast_capacity * SET_FILTER_STRIDE));
}

static uint32_t* held(uint32_t offset) {
    switch (offset) {
        case SET_RSS:
            return &rss;
        case SET_UNICAST_COUNT:
            return &unicast_count;
        case SET_MULTICAST_COUNT:
            return &multicast_count;
        default:
            any_word = nondet_u32();
            return offset == followed ? &followed_value : &any_word;
    }
}

uint32_t device_read32(uint32_t address) {
    __CPROVER_assert(listed(address - SETTINGS_BASE), "a read stays inside the listed words");
    return *held(address - SETTINGS_BASE);
}

void device_write32(uint32_t address, uint32_t value) {
    __CPROVER_assert(listed(address - SETTINGS_BASE), "a write stays inside the listed words");
    *held(address - SETTINGS_BASE) = value;
}

/* The bits of a word that are settings in the new bank. The others may hold anything. */
static uint32_t settings_of(uint32_t offset) {
    if (offset == SET_RSS) {
        return (rss & RSS_ON) != 0 ? UINT32_MAX : RSS_ON;
    }
    if (within(offset, SET_HASH_TYPES, 4 + KEY)) {
        return (rss & RSS_ON) != 0 ? UINT32_MAX : 0;
    }
    if (within(offset, SET_RSS_TABLE, LONGEST_TABLE)) {
        const uint32_t mask = (rss >> 8) & 0xFF;
        uint32_t bits = 0;
        for (uint32_t byte = 0; byte < 4; ++byte) {
            if ((rss & RSS_ON) != 0 && offset - SET_RSS_TABLE + byte <= mask) {
                bits |= 0xFFU << (8 * byte);
            }
        }
        return bits;
    }
    if (within(offset, SET_UNICAST, SET_MULTICAST - SET_UNICAST)) {
        return (offset - SET_UNICAST) / SET_FILTER_STRIDE < unicast_count ? UINT32_MAX : 0;
    }
    if (offset >= SET_MULTICAST) {
        return (offset - SET_MULTICAST) / SET_FILTER_STRIDE < multicast_count ? UINT32_MAX : 0;
    }
    return UINT32_MAX;
}

/* The bits that the table of the window does not name. */
static uint32_t reserved_of(uint32_t offset) {
    switch (offset) {
        case SET_RX_MODE:
            return ~0xFU;
        case SET_MAC_HIGH:
            return ~0xFFFFU;
        case SET_RSS:
            return 0xFE;
        default:
            return 0;
    }
}

static uint32_t rss_word(uint32_t offset, uint32_t before) {
    const uint32_t entries = half(DATA + 4) + 1;
    if (offset == SET_RSS) {
        return RSS_ON | ((entries - 1) << 8) | (half(DATA + 6) << 16);
    }
    if (offset == SET_HASH_TYPES) {
        return word(DATA);
    }
    if (within(offset, SET_RSS_KEY, KEY)) {
        return word(DATA + 8 + (2 * entries) + 3 + (offset - SET_RSS_KEY));
    }
    if (within(offset, SET_RSS_TABLE, LONGEST_TABLE)) {
        uint32_t value = 0;
        for (uint32_t byte = 0; byte < 4; ++byte) {
            const uint32_t entry = offset - SET_RSS_TABLE + byte;
            value |= entry < entries ? (uint32_t)command[DATA + 8 + (2 * entry)] << (8 * byte) : 0;
        }
        return value;
    }
    return before;
}

/* What the word holds after the command, if it held `before`. */
static uint32_t expected(uint32_t kind, uint32_t offset, uint32_t before) {
    const uint32_t vlan = half(DATA);
    const bool vlan_word = offset == SET_VLAN + (vlan / 32 * 4);
    const uint32_t queue = (offset - SET_COALESCING) / SET_COALESCING_STRIDE;
    const bool coalescing = within(offset, SET_COALESCING, SET_RSS_TABLE - SET_COALESCING);
    const uint32_t limit = word(DATA + (offset % SET_COALESCING_STRIDE));
    switch (kind) {
        case PROMISC:
            return offset == SET_RX_MODE ? (before & ~1U) | command[DATA] : before;
        case ALLMULTI:
            return offset == SET_RX_MODE ? (before & ~2U) | (2U * command[DATA]) : before;
        case MAC_ADDR_SET:
            if (offset == SET_MAC_LOW) {
                return word(DATA);
            }
            return offset == SET_MAC_HIGH ? half(DATA + 4) : before;
        case VLAN_ADD:
            return vlan_word ? before | (1U << (vlan % 32)) : before;
        case VLAN_DEL:
            return vlan_word ? before & ~(1U << (vlan % 32)) : before;
        case VQ_PAIRS_SET:
            if (offset == SET_RSS) {
                return 0;
            }
            return offset == SET_PAIRS ? half(DATA) : before;
        case RSS_CONFIG:
            return rss_word(offset, before);
        case COAL_TX_SET:
            return coalescing && queue % 2 == 1 ? limit : before;
        case COAL_RX_SET:
            return coalescing && queue % 2 == 0 ? limit : before;
        default:
            return before;
    }
}

/* The commands that ctrl_validate accepts. */
static uint32_t valid_length(uint32_t kind) {
    const uint32_t entries = half(DATA + 4) + 1;
    switch (kind) {
        case PROMISC:
        case ALLMULTI:
            __CPROVER_assume(command[DATA] <= 1);
            return DATA + 1;
        case MAC_ADDR_SET:
            __CPROVER_assume(command[DATA] % 2 == 0);
            return DATA + 6;
        case VLAN_ADD:
        case VLAN_DEL:
            __CPROVER_assume(half(DATA) <= 4095);
            return DATA + 2;
        case VQ_PAIRS_SET:
            __CPROVER_assume(half(DATA) >= 1 && half(DATA) <= pairs);
            return DATA + 2;
        case RSS_CONFIG:
            __CPROVER_assume(entries == 1 || entries == 2 || entries == 4 || entries == 8 ||
                             entries == 16 || entries == 32 || entries == 64 ||
                             entries == LONGEST_TABLE);
            __CPROVER_assume(word(DATA) < 64 && half(DATA + 6) < pairs);
            for (uint32_t entry = 0; entry < LONGEST_TABLE; ++entry) {
                __CPROVER_assume(entry >= entries || half(DATA + 8 + (2 * entry)) < pairs);
            }
            __CPROVER_assume(half(DATA + 8 + (2 * entries)) >= 1);
            __CPROVER_assume(half(DATA + 8 + (2 * entries)) <= pairs);
            __CPROVER_assume(command[DATA + 8 + (2 * entries) + 2] == KEY);
            return DATA + 8 + (2 * entries) + 3 + KEY;
        default:
            return DATA + 8;
    }
}

void check(void);
void check(void) {
    for (uint32_t i = 0; i < COPY; ++i) {
        command[i] = nondet_u8();
    }
    command[0] = COMMAND >> 8;
    command[1] = COMMAND & 0xFF;
    pairs = nondet_u32();
    __CPROVER_assume(pairs >= 1 && pairs <= MAX_PAIRS);
    unicast_capacity = nondet_u32();
    multicast_capacity = nondet_u32();
    __CPROVER_assume(unicast_capacity <= MOST_UNICAST && multicast_capacity <= MOST_MULTICAST);
    const uint32_t length = valid_length(COMMAND);

    followed = nondet_u32();
    __CPROVER_assume(listed(followed));
    followed_value = nondet_u32();
    rss = nondet_u32();
    unicast_count = nondet_u32();
    multicast_count = nondet_u32();
    const uint32_t before = *held(followed);

    settings_edit(command, length, pairs);

    /* A reserved bit that was set may be cleared. */
    const uint32_t wanted = expected(COMMAND, followed, before);
    const uint32_t free = ~settings_of(followed) | (wanted & reserved_of(followed));
    __CPROVER_assert(((*held(followed) ^ wanted) & ~free) == 0,
                     "the word holds what the command leaves there");
}
