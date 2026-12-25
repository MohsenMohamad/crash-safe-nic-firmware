#pragma once

/* The control command slot, and the settings generations that a command waits
 * for. */

#include <stdint.h>

/* What the last service of CTRL and of TABLE read. */
struct ctrl_state {
    uint32_t slot;    /* CC_STATE */
    uint32_t number;  /* CC_SEQ */
    uint32_t settled; /* 1 if TBL_OLDEST was equal to TBL_GEN, otherwise 0 */
};

void ctrl_serve_command(struct ctrl_state* ctrl);
void ctrl_serve_table(struct ctrl_state* ctrl);

/* Reads the levels of CTRL and TABLE. Returns the bits of the events whose level
 * differs from the last service. */
[[nodiscard]] uint32_t ctrl_changed_events(const struct ctrl_state* ctrl);
