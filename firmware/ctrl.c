#include "firmware/ctrl.h"

#include <string.h>

#include "firmware/hal.h"
#include "interface/registers.h"
#include "interface/settings.h"

/* Fields of CC_STATE and CC_DONE. */
enum : uint32_t {
    SLOT_FULL = 1U << 0U,
    SLOT_TRUNCATED = 1U << 1U,
    SLOT_LENGTH_SHIFT = 16,
    DONE_NUMBER_MASK = 0xFFFF,
    DONE_STATUS_SHIFT = 16,
};

/* The status byte. */
enum : uint32_t {
    STATUS_OK = 0,
    STATUS_ERR = 1,
};

/* The features that commands need, docs/spec/host-interface.md, "Offered features". */
enum : uint64_t {
    FEATURE_CTRL_VQ = 1ULL << 17U,
    FEATURE_CTRL_RX = 1ULL << 18U,
    FEATURE_CTRL_VLAN = 1ULL << 19U,
    FEATURE_MQ = 1ULL << 22U,
    FEATURE_CTRL_MAC_ADDR = 1ULL << 23U,
    FEATURE_NOTF_COAL = 1ULL << 53U,
    FEATURE_RSS = 1ULL << 60U,
};

/* Limits of the fields. */
enum : uint32_t {
    MAX_VLAN = 4095,
    ALL_HASH_TYPES = 0x3F,
    MAX_MASK = 127,
};

/* Lengths of the commands, class and command included. */
enum : uint32_t {
    HEADER_SIZE = 2,
    SWITCH_SIZE = 3, /* PROMISC, ALLMULTI */
    NUMBER_SIZE = 4, /* VLAN_ADD, VLAN_DEL, VQ_PAIRS_SET */
    ADDRESS_COMMAND_SIZE = HEADER_SIZE + SETTINGS_ADDRESS_SIZE,
    COALESCING_SIZE = 10,
    /* RSS_CONFIG behind its table: u16 max_tx_vq, u8 key_length, key. */
    RSS_TAIL_SIZE = 3 + SETTINGS_KEY_SIZE,
};

/* MAC_TABLE_SET: u32 count and the entries, twice. */
enum : uint32_t {
    WORD_SIZE = 4,
    COUNT_SIZE = 4,
    UNICAST_COUNT = HEADER_SIZE,
    UNICAST_ENTRIES = UNICAST_COUNT + COUNT_SIZE,
    EMPTY_TABLE_SIZE = UNICAST_ENTRIES + COUNT_SIZE,
    /* More addresses than this are in no command that fits the window. Up to here no
     * length below can wrap (CTL-18). */
    MAX_ADDRESSES = (COMMAND_SIZE - EMPTY_TABLE_SIZE) / SETTINGS_ADDRESS_SIZE,
};
static_assert(MAX_ADDRESSES == 681, "docs/spec/behavior.md, \"Parameters\"");
static_assert((CTRL_COPY_SIZE % WORD_SIZE) == 0, "copied in words");
static_assert(CTRL_COPY_SIZE >= FIELD_TABLE + (2 * (MAX_MASK + 1)) + RSS_TAIL_SIZE,
              "every RSS_CONFIG fits");
static_assert(EMPTY_TABLE_SIZE +
                      ((SETTINGS_MAX_UNICAST + SETTINGS_MAX_MULTICAST) * SETTINGS_ADDRESS_SIZE) <=
                  CTRL_COPY_SIZE,
              "a longer MAC_TABLE_SET has a list that overflows");

static uint32_t code_of(const uint8_t* command) {
    return ((uint32_t)command[0] << 8U) | command[1];
}

/* Every command needs CTRL_VQ and one more feature. Returns 0 for an unknown command. */
static uint64_t needed_features(uint32_t code) {
    switch (code) {
        case COMMAND_PROMISC:
        case COMMAND_ALLMULTI:
        case COMMAND_MAC_TABLE_SET:
            return FEATURE_CTRL_VQ | FEATURE_CTRL_RX;
        case COMMAND_MAC_ADDR_SET:
            return FEATURE_CTRL_VQ | FEATURE_CTRL_MAC_ADDR;
        case COMMAND_VLAN_ADD:
        case COMMAND_VLAN_DEL:
            return FEATURE_CTRL_VQ | FEATURE_CTRL_VLAN;
        case COMMAND_VQ_PAIRS_SET:
            return FEATURE_CTRL_VQ | FEATURE_MQ;
        case COMMAND_RSS_CONFIG:
            return FEATURE_CTRL_VQ | FEATURE_RSS;
        case COMMAND_COAL_TX_SET:
        case COMMAND_COAL_RX_SET:
            return FEATURE_CTRL_VQ | FEATURE_NOTF_COAL;
        default:
            return 0;
    }
}

/* HIF-02. An unknown command needs nothing, and is refused for its code. */
static bool is_negotiated(uint32_t code, uint64_t features) {
    const uint64_t needed = needed_features(code);
    return (features & needed) == needed;
}

bool ctrl_mac_table_fits(uint32_t unicast, uint32_t multicast, uint32_t data_length) {
    if ((unicast > MAX_ADDRESSES) || (multicast > (MAX_ADDRESSES - unicast))) {
        return false;
    }
    const uint32_t entries = (unicast + multicast) * SETTINGS_ADDRESS_SIZE;
    return data_length == ((2U * COUNT_SIZE) + entries);
}

/* Where the count of the second list is, or 0 if the command ends before the end of
 * this count. `unicast` is any value. */
static uint32_t find_multicast_count(uint32_t unicast, uint32_t length) {
    if (unicast > MAX_ADDRESSES) {
        return 0;
    }
    const uint32_t offset = UNICAST_ENTRIES + (unicast * SETTINGS_ADDRESS_SIZE);
    return ((offset + COUNT_SIZE) <= length) ? offset : 0U;
}

static bool is_mac_table_valid(const uint8_t* command, uint32_t length) {
    if (length < EMPTY_TABLE_SIZE) {
        return false;
    }
    const uint32_t unicast = settings_field32(command, UNICAST_COUNT);
    const uint32_t offset = find_multicast_count(unicast, length);
    if (offset == 0U) {
        return false;
    }
    const uint32_t multicast = settings_field32(command, offset);
    return ctrl_mac_table_fits(unicast, multicast, length - HEADER_SIZE);
}

static bool is_rss_valid(const uint8_t* command, uint32_t length, uint32_t pairs) {
    if (length < FIELD_TABLE) {
        return false;
    }
    const uint32_t mask = settings_field16(command, FIELD_MASK);
    /* `mask` & (`mask` + 1) is 0 exactly if `mask` + 1 is a power of two. */
    if ((mask > MAX_MASK) || ((mask & (mask + 1U)) != 0U)) {
        return false;
    }
    const uint32_t tail = FIELD_TABLE + (2U * (mask + 1U));
    /* From here on, every offset is inside the command. */
    if (length != (tail + RSS_TAIL_SIZE)) {
        return false;
    }
    if ((settings_field32(command, FIELD_HASH_TYPES) & ~ALL_HASH_TYPES) != 0U) {
        return false;
    }
    if (settings_field16(command, FIELD_UNCLASSIFIED) >= pairs) {
        return false;
    }
    for (uint32_t offset = FIELD_TABLE; offset < tail; offset += 2U) {
        if (settings_field16(command, offset) >= pairs) {
            return false;
        }
    }
    const uint32_t max_tx_vq = settings_field16(command, tail);
    if ((max_tx_vq == 0U) || (max_tx_vq > pairs)) {
        return false;
    }
    return command[tail + 2U] == SETTINGS_KEY_SIZE;
}

/* PROMISC and ALLMULTI. */
static bool is_switch_valid(const uint8_t* command, uint32_t length) {
    if (length != SWITCH_SIZE) {
        return false;
    }
    return command[FIELD_VALUE] <= 1U;
}

static bool is_address_valid(const uint8_t* command, uint32_t length) {
    if (length != ADDRESS_COMMAND_SIZE) {
        return false;
    }
    return (command[FIELD_VALUE] & 1U) == 0U;
}

/* VLAN_ADD, VLAN_DEL and VQ_PAIRS_SET. */
static bool is_number_valid(const uint8_t* command, uint32_t length, uint32_t least,
                            uint32_t most) {
    if (length != NUMBER_SIZE) {
        return false;
    }
    const uint32_t number = settings_field16(command, FIELD_VALUE);
    if (number < least) {
        return false;
    }
    return number <= most;
}

/* The rows of docs/spec/host-interface.md, "Control commands". Every row looks at the
 * length before it reads a field. */
static bool is_data_valid(const uint8_t* command, uint32_t length, uint32_t pairs) {
    switch (code_of(command)) {
        case COMMAND_PROMISC:
        case COMMAND_ALLMULTI:
            return is_switch_valid(command, length);
        case COMMAND_MAC_TABLE_SET:
            return is_mac_table_valid(command, length);
        case COMMAND_MAC_ADDR_SET:
            return is_address_valid(command, length);
        case COMMAND_VLAN_ADD:
        case COMMAND_VLAN_DEL:
            return is_number_valid(command, length, 0, MAX_VLAN);
        case COMMAND_VQ_PAIRS_SET:
            return is_number_valid(command, length, 1, pairs);
        case COMMAND_RSS_CONFIG:
            return is_rss_valid(command, length, pairs);
        case COMMAND_COAL_TX_SET:
        case COMMAND_COAL_RX_SET:
            return length == COALESCING_SIZE;
        default:
            return false;
    }
}

uint32_t ctrl_validate(const uint8_t* command, uint32_t length, bool truncated, uint64_t features,
                       uint32_t pairs) {
    const uint32_t code = code_of(command);
    if (!is_negotiated(code, features)) {
        return STATUS_ERR;
    }
    if (truncated) {
        return (code == COMMAND_MAC_TABLE_SET) ? STATUS_OK : STATUS_ERR; /* CTL-13 */
    }
    /* `command` ends here, and no other command that is OK is longer. */
    if (length > CTRL_COPY_SIZE) {
        return STATUS_ERR;
    }
    if (!is_data_valid(command, length, pairs)) {
        return STATUS_ERR;
    }
    return STATUS_OK;
}

/* Copies the words of the window from `from`, a multiple of 4, up to the one that holds
 * the byte before `end`. They go to `to` in the copy. CCX-01: no call of one execution
 * overlaps another. */
static void copy_command(struct ctrl_execution* execution, uint32_t to, uint32_t from,
                         uint32_t end) {
    for (uint32_t offset = 0; (from + offset) < end; offset += WORD_SIZE) {
        const uint32_t word = hal_read_command(from + offset);
        /* Without a loop, because the longest commands need this time (LOP-04). */
        uint8_t* const bytes = &execution->command[to + offset];
        bytes[0] = (uint8_t)word;
        bytes[1] = (uint8_t)(word >> 8U);
        bytes[2] = (uint8_t)(word >> 16U);
        bytes[3] = (uint8_t)(word >> 24U);
    }
}

/* Steps 2 and 3 for a MAC_TABLE_SET that is longer than the copy, when its first word
 * is copied. At least one of its lists overflows. The copy gets the counts and the
 * entries that will be stored. Returns whether the command is valid. */
static bool take_long_mac_table(struct ctrl_execution* execution,
                                const struct settings_sizes* sizes) {
    const uint32_t start = 2U * WORD_SIZE; /* In the copy, behind the first count */
    copy_command(execution, WORD_SIZE, WORD_SIZE, start);
    execution->unicast.count = settings_field32(execution->command, UNICAST_COUNT);
    const uint32_t count = find_multicast_count(execution->unicast.count, execution->length);
    if (count == 0U) {
        return false;
    }
    /* Without the first list, the copy goes on with the word in which the second count
     * begins. That is behind the words already read, because the list is not empty. */
    const uint32_t from =
        (execution->unicast.count <= sizes->unicast) ? start : (count - (count % WORD_SIZE));
    copy_command(execution, start, from, count + COUNT_SIZE);
    const uint32_t copied_count = (count + start) - from;
    execution->multicast.count = settings_field32(execution->command, copied_count);
    execution->multicast.entries = copied_count + COUNT_SIZE;
    if (!ctrl_mac_table_fits(execution->unicast.count, execution->multicast.count,
                             execution->length - HEADER_SIZE)) {
        return false;
    }
    if (execution->multicast.count <= sizes->multicast) {
        /* The word with the end of the count can hold the start of the first entry. */
        const uint32_t end = count + COUNT_SIZE;
        const uint32_t next = end + ((WORD_SIZE - (end % WORD_SIZE)) % WORD_SIZE);
        copy_command(execution, (next + start) - from, next,
                     end + (execution->multicast.count * SETTINGS_ADDRESS_SIZE));
    }
    return true;
}

/* The lists of a MAC_TABLE_SET that ctrl_validate has accepted. */
static void find_lists(struct ctrl_execution* execution, uint32_t truncated) {
    if (truncated != 0U) {
        /* CTL-13: both overflow, whatever the counts say. */
        execution->unicast.count = UINT32_MAX;
        execution->multicast.count = UINT32_MAX;
        return;
    }
    execution->unicast.count = settings_field32(execution->command, UNICAST_COUNT);
    const uint32_t count = find_multicast_count(execution->unicast.count, execution->length);
    execution->multicast.count = settings_field32(execution->command, count);
    execution->multicast.entries = count + COUNT_SIZE;
}

/* Steps 2 and 3, when the first word is copied. `truncated` is SLOT_TRUNCATED or 0.
 * Returns the status. */
static uint32_t take_command(struct ctrl_execution* execution, uint32_t truncated,
                             const struct settings_sizes* sizes) {
    const uint32_t low = hal_read(REG_FEAT_DRIVER_LOW);
    const uint32_t high = hal_read(REG_FEAT_DRIVER_HIGH);
    const uint64_t features = low | ((uint64_t)high << 32U);
    const uint32_t code = code_of(execution->command);
    const uint32_t length = execution->length;
    if ((code == COMMAND_MAC_TABLE_SET) && (truncated == 0U) && (length > CTRL_COPY_SIZE)) {
        if (!is_negotiated(code, features)) {
            return STATUS_ERR;
        }
        if (!take_long_mac_table(execution, sizes)) {
            return STATUS_ERR;
        }
        return STATUS_OK;
    }

    const uint32_t end = (length < CTRL_COPY_SIZE) ? length : CTRL_COPY_SIZE;
    copy_command(execution, WORD_SIZE, WORD_SIZE, end);
    const uint32_t status =
        ctrl_validate(execution->command, length, truncated != 0U, features, sizes->pairs);
    if ((code == COMMAND_MAC_TABLE_SET) && (status == STATUS_OK)) {
        find_lists(execution, truncated);
    }
    return status;
}

/* Between two executions everything is 0. This also ends or drops a waiting one. */
static void forget(struct ctrl_execution* execution) {
    (void)memset(execution, 0, sizeof *execution);
}

/* Step 6. */
static void complete(struct ctrl_state* ctrl, uint32_t status, struct trace_state* trace,
                     uint32_t now) {
    hal_write(REG_CC_DONE,
              (ctrl->execution.number & DONE_NUMBER_MASK) | (status << DONE_STATUS_SHIFT));
    ctrl->slot = 0; /* The slot keeps its number. */
    trace_record(trace, now, TRACE_COMPLETED, (uint16_t)status);
    forget(&ctrl->execution);
}

uint32_t ctrl_read_settled(void) {
    const uint32_t oldest = hal_read(REG_TBL_OLDEST);
    const uint32_t generation = hal_read(REG_TBL_GEN);
    return (oldest == generation) ? 1U : 0U;
}

/* From BEGIN in step 4 on. Returns the level of TABLE that step 5 read. If the CPU stops
 * before CC_DONE, the command is still in the slot and runs again (R8, R9). */
static uint32_t edit_and_complete(struct ctrl_state* ctrl, const struct settings_sizes* sizes,
                                  struct trace_state* trace, uint32_t now) {
    struct ctrl_execution* execution = &ctrl->execution;
    settings_begin();
    if (code_of(execution->command) == COMMAND_MAC_TABLE_SET) {
        settings_replace_filters(sizes, execution->command, &execution->unicast,
                                 &execution->multicast);
    } else {
        settings_edit(execution->command, execution->length, sizes->pairs);
    }
    settings_commit();
    const uint32_t settled = ctrl_read_settled();
    if (settled != 0U) {
        complete(ctrl, STATUS_OK, trace, now);
    } else {
        execution->waits = CTRL_WAITS_TO_END;
    }
    return settled;
}

void ctrl_serve_command(struct ctrl_state* ctrl, const struct settings_sizes* sizes,
                        struct trace_state* trace, uint32_t now) {
    struct ctrl_execution* execution = &ctrl->execution;
    ctrl->slot = hal_read(REG_CC_STATE);
    ctrl->number = hal_read(REG_CC_SEQ);
    if ((ctrl->slot & SLOT_FULL) == 0U) {
        return;
    }
    if ((execution->waits != CTRL_IDLE) && (execution->number == ctrl->number)) {
        return; /* CCX-02: it goes on in a TABLE pass. */
    }
    forget(execution);
    execution->number = ctrl->number;
    execution->length = ctrl->slot >> SLOT_LENGTH_SHIFT;
    execution->unicast.entries = UNICAST_ENTRIES;
    copy_command(execution, 0, 0, WORD_SIZE);
    trace_record(trace, now, TRACE_COMMAND, (uint16_t)code_of(execution->command));

    const uint32_t status = take_command(execution, ctrl->slot & SLOT_TRUNCATED, sizes);
    if (status != STATUS_OK) {
        complete(ctrl, status, trace, now); /* CTL-01: nothing was written. */
        return;
    }
    if (ctrl_read_settled() == 0U) {
        execution->waits = CTRL_WAITS_TO_EDIT; /* TBL-03 */
        return;
    }
    /* `settled` keeps its value: it belongs to the service of TABLE. */
    (void)edit_and_complete(ctrl, sizes, trace, now);
}

void ctrl_serve_table(struct ctrl_state* ctrl, const struct settings_sizes* sizes,
                      struct trace_state* trace, uint32_t now) {
    struct ctrl_execution* execution = &ctrl->execution;
    ctrl->settled = ctrl_read_settled();
    if ((ctrl->settled == 0U) || (execution->waits == CTRL_IDLE)) {
        return;
    }
    /* Not kept as the last service of CTRL. If the slot has changed, that event is still
     * to be served. */
    const uint32_t slot = hal_read(REG_CC_STATE);
    const uint32_t number = hal_read(REG_CC_SEQ);
    if (((slot & SLOT_FULL) == 0U) || (number != execution->number)) {
        forget(execution); /* CCX-03 */
        return;
    }
    if (execution->waits == CTRL_WAITS_TO_END) {
        complete(ctrl, STATUS_OK, trace, now);
        return;
    }
    ctrl->settled = edit_and_complete(ctrl, sizes, trace, now);
}

uint32_t ctrl_changed_events(const struct ctrl_state* ctrl, uint32_t reset_waits) {
    const uint32_t slot = hal_read(REG_CC_STATE);
    const uint32_t number = hal_read(REG_CC_SEQ);
    const uint32_t settled = ctrl_read_settled();
    /* A command or a reset waits for the moment at which the two generations are equal.
     * If they are, its event was lost, whatever the last service of TABLE read. */
    uint32_t expected = ctrl->settled;
    if ((ctrl->execution.waits != CTRL_IDLE) || (reset_waits != 0U)) {
        expected = 0;
    }
    uint32_t changed = 0;
    if ((slot != ctrl->slot) || (number != ctrl->number)) {
        changed |= 1U << EVENT_CTRL;
    }
    if (settled != expected) {
        changed |= 1U << EVENT_TABLE;
    }
    return changed;
}
