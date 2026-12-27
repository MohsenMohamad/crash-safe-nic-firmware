#pragma once

/* The control command slot, the execution of the command in it, and the settings
 * generations that an execution waits for. */

#include <stdint.h>

#include "firmware/settings.h"
#include "firmware/trace.h"
#include "interface/firmware_units.h"

/* The longest command that is stored in full is an RSS_CONFIG of 309 bytes. This is
 * the same in whole words. */
enum : uint32_t { CTRL_COPY_SIZE = 312 };

/* What an execution waits for. Only a command that returns OK waits. */
enum : uint32_t {
    CTRL_IDLE = 0,          /* There is no execution, or it does not wait */
    CTRL_WAITS_TO_EDIT = 1, /* Step 4 */
    CTRL_WAITS_TO_END = 2,  /* Step 5 */
};

/* One execution, docs/spec/firmware.md, "Control command execution". It is all 0
 * between two executions, so a finished command leaves nothing behind. */
struct ctrl_execution {
    uint32_t waits;               /* One of the values above */
    uint32_t number;              /* CC_SEQ of the command */
    uint32_t length;              /* Bytes in the window */
    struct settings_list unicast; /* The lists of a MAC_TABLE_SET, in the copy */
    struct settings_list multicast;
    uint8_t command[CTRL_COPY_SIZE];
};

struct ctrl_state {
    /* What the last service of CTRL and of TABLE read. */
    uint32_t slot;    /* CC_STATE. 0 after CC_DONE */
    uint32_t number;  /* CC_SEQ */
    uint32_t settled; /* 1 if TBL_OLDEST was equal to TBL_GEN, otherwise 0 */
    struct ctrl_execution execution;
};

/* Starts the execution of a new command. `now` is the pass time. */
void ctrl_serve_command(struct ctrl_state* ctrl, const struct settings_sizes* sizes,
                        struct trace_state* trace, uint32_t now);

/* Continues an execution that waits. */
void ctrl_serve_table(struct ctrl_state* ctrl, const struct settings_sizes* sizes,
                      struct trace_state* trace, uint32_t now);

/* Reads the level of TABLE: 1 if no received packet holds an older generation of the
 * settings, otherwise 0. */
[[nodiscard]] uint32_t ctrl_read_settled(void);

/* Reads the levels of CTRL and TABLE. Returns the bits of the events whose level
 * differs from what the firmware expects. `reset_waits` is 1 if a host reset waits for
 * TABLE, otherwise 0. */
[[nodiscard]] uint32_t ctrl_changed_events(const struct ctrl_state* ctrl, uint32_t reset_waits);
