#include <stdint.h>

#include "interface/firmware_units.h"
#include "tests/cbmc/cbmc.h"

/* ctrl_validate, for every command that its declaration allows: any length up to the
 * window, any truncated command, any features and 1 to 4 pairs. The bytes behind a
 * short command hold anything, so a verdict that depends on them is found.
 *
 * The rule table was written from the command table and the CTL rules of
 * docs/spec/host-interface.md, and shares nothing with host/reference. */

enum : uint32_t { WINDOW = 4096, COPY = 312, DATA = 2, KEY = 40, LONGEST_TABLE = 128 };
enum : uint32_t { MAC_TABLE_SET = 0x0100, NO_COMMAND = 0xFFFF };

// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): filled by check.
static uint8_t command[COPY];

static uint32_t half(uint32_t place) {
    return command[place] | ((uint32_t)command[place + 1] << 8);
}

static uint32_t word(uint32_t place) { return half(place) | (half(place + 2) << 16); }

/* The bit of the feature that a command needs beside CTRL_VQ, or NO_COMMAND. */
static uint32_t feature_of(uint32_t code) {
    switch (code) {
        case 0x0000: /* PROMISC */
        case 0x0001: /* ALLMULTI */
        case MAC_TABLE_SET:
            return 18; /* CTRL_RX */
        case 0x0101:   /* MAC_ADDR_SET */
            return 23; /* CTRL_MAC_ADDR */
        case 0x0200:   /* VLAN_ADD */
        case 0x0201:   /* VLAN_DEL */
            return 19; /* CTRL_VLAN */
        case 0x0400:   /* VQ_PAIRS_SET */
            return 22; /* MQ */
        case 0x0401:   /* RSS_CONFIG */
            return 60; /* RSS */
        case 0x0600:   /* COAL_TX_SET */
        case 0x0601:   /* COAL_RX_SET */
            return 53; /* VQ_NOTF_COAL */
        default:
            return NO_COMMAND;
    }
}

/* Whole numbers without a wrap: a count of the command has up to 32 bits. */
static bool mac_table_is_legal(uint64_t size) {
    if (size < 8) {
        return false;
    }
    const uint64_t unicast = word(DATA);
    const uint64_t second = 4 + (6 * unicast);
    if (second + 4 > size) {
        return false;
    }
    const uint64_t multicast = word(DATA + (uint32_t)second);
    return size == second + 4 + (6 * multicast);
}

static bool rss_is_legal(uint32_t size, uint32_t pairs) {
    if (size < 8) {
        return false;
    }
    const uint32_t entries = half(DATA + 4) + 1;
    bool legal = word(DATA) < 64 && half(DATA + 6) < pairs;
    legal = legal && (entries == 1 || entries == 2 || entries == 4 || entries == 8 ||
                      entries == 16 || entries == 32 || entries == 64 || entries == LONGEST_TABLE);
    if (!legal || size != 8 + (2 * entries) + 3 + KEY) {
        return false;
    }
    for (uint32_t entry = 0; entry < LONGEST_TABLE; ++entry) {
        legal = legal && (entry >= entries || half(DATA + 8 + (2 * entry)) < pairs);
    }
    const uint32_t behind = DATA + 8 + (2 * entries);
    const uint32_t largest_tx = half(behind);
    return legal && largest_tx >= 1 && largest_tx <= pairs && command[behind + 2] == KEY;
}

static bool is_legal(uint32_t length, bool truncated, uint64_t features, uint32_t pairs) {
    const uint32_t code = ((uint32_t)command[0] << 8) | command[1];
    const uint32_t feature = feature_of(code);
    if (feature == NO_COMMAND || (features >> feature & 1) == 0) {
        return false;
    }
    if ((features >> 17 & 1) == 0) { /* CTRL_VQ, which all commands need */
        return false;
    }
    if (truncated) {
        return code == MAC_TABLE_SET;
    }
    const uint32_t size = length - DATA;
    switch (code) {
        case 0x0000:
        case 0x0001:
            return size == 1 && command[DATA] <= 1;
        case MAC_TABLE_SET:
            return mac_table_is_legal(size);
        case 0x0101:
            return size == 6 && command[DATA] % 2 == 0;
        case 0x0200:
        case 0x0201:
            return size == 2 && half(DATA) <= 4095;
        case 0x0400:
            return size == 2 && half(DATA) >= 1 && half(DATA) <= pairs;
        case 0x0401:
            return rss_is_legal(size, pairs);
        default:
            return size == 8;
    }
}

void check(void);
void check(void) {
    for (uint32_t i = 0; i < COPY; ++i) {
        command[i] = nondet_u8();
    }
    const uint32_t length = nondet_u32();
    const bool truncated = nondet_bool();
    const uint64_t features = nondet_u64();
    const uint32_t pairs = nondet_u32();
    __CPROVER_assume(length >= DATA && length <= WINDOW);
    __CPROVER_assume(!truncated || length == WINDOW);
    __CPROVER_assume(pairs >= 1 && pairs <= 4);
    /* ctrl_mac_table_fits decides about these. */
    __CPROVER_assume(truncated || length <= COPY || command[0] != 1 || command[1] != 0);
    const uint32_t expected = is_legal(length, truncated, features, pairs) ? 0 : 1;
    const uint32_t status = ctrl_validate(command, length, truncated, features, pairs);
    __CPROVER_assert(status == expected, "the status follows the rule table");
}
