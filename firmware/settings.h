#pragma once

/* Transactions on the settings bank. The edits read a command that `ctrl` has
 * validated and write only the shadow bank, so a CPU stop inside of one leaves the
 * active settings as they were (DEV-03). */

#include <stdint.h>

#include "interface/firmware_units.h"

/* The address map has room for this many filter entries. */
enum : uint32_t {
    SETTINGS_MAX_UNICAST = 16,
    SETTINGS_MAX_MULTICAST = 32,
};

/* The control commands, as class * 256 + command. */
enum : uint32_t {
    COMMAND_PROMISC = 0x000,
    COMMAND_ALLMULTI = 0x001,
    COMMAND_MAC_TABLE_SET = 0x100,
    COMMAND_MAC_ADDR_SET = 0x101,
    COMMAND_VLAN_ADD = 0x200,
    COMMAND_VLAN_DEL = 0x201,
    COMMAND_VQ_PAIRS_SET = 0x400,
    COMMAND_RSS_CONFIG = 0x401,
    COMMAND_COAL_TX_SET = 0x600,
    COMMAND_COAL_RX_SET = 0x601,
};

/* Where the fields of a command are, counted from its class byte. */
enum : uint32_t {
    FIELD_VALUE = 2, /* PROMISC, ALLMULTI, MAC_ADDR_SET, VLAN_ADD, VLAN_DEL, VQ_PAIRS_SET */
    FIELD_MAX_PACKETS = 2,
    FIELD_MAX_USECS = 6,
    FIELD_HASH_TYPES = 2,
    FIELD_MASK = 6,
    FIELD_UNCLASSIFIED = 8,
    FIELD_TABLE = 10,
};

enum : uint32_t {
    SETTINGS_ADDRESS_SIZE = 6, /* A MAC address in a command */
    SETTINGS_KEY_SIZE = 40,    /* The RSS key */
};

/* HW_CAPS, after the check of start step 1. */
struct settings_sizes {
    uint32_t pairs;     /* P, 1 to 4 */
    uint32_t unicast;   /* Entries of the unicast table, at most SETTINGS_MAX_UNICAST */
    uint32_t multicast; /* Entries of the multicast table, at most SETTINGS_MAX_MULTICAST */
};

/* One list of a MAC_TABLE_SET. */
struct settings_list {
    uint32_t count;   /* Any value */
    uint32_t entries; /* Where they begin. Used only if `count` does not exceed the table */
};

/* A little-endian field of a command, which may lie at any offset. */
[[nodiscard]] uint32_t settings_field16(const uint8_t* command, uint32_t offset);
[[nodiscard]] uint32_t settings_field32(const uint8_t* command, uint32_t offset);

/* The edit of MAC_TABLE_SET (CTL-10 to CTL-13), whose lists are in `command`. All
 * other edits are in settings_edit of interface/firmware_units.h. */
void settings_replace_filters(const struct settings_sizes* sizes, const uint8_t* command,
                              const struct settings_list* unicast,
                              const struct settings_list* multicast);

/* BEGIN and COMMIT. TBL-04: both, and the edit between them, belong to one pass. */
void settings_begin(void);
/* An edit too: the reset values for everything but the MAC address. */
void settings_fill_defaults(void);
void settings_commit(void);
