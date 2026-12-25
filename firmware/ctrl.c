#include "firmware/ctrl.h"

#include "firmware/hal.h"
#include "interface/registers.h"

/* The level of TABLE: no received packet holds an older generation. */
static uint32_t read_settled(void) {
    const uint32_t oldest = hal_read(REG_TBL_OLDEST);
    const uint32_t generation = hal_read(REG_TBL_GEN);
    return (oldest == generation) ? 1U : 0U;
}

void ctrl_serve_command(struct ctrl_state* ctrl) {
    ctrl->slot = hal_read(REG_CC_STATE);
    ctrl->number = hal_read(REG_CC_SEQ);
}

void ctrl_serve_table(struct ctrl_state* ctrl) { ctrl->settled = read_settled(); }

uint32_t ctrl_changed_events(const struct ctrl_state* ctrl) {
    const uint32_t slot = hal_read(REG_CC_STATE);
    const uint32_t number = hal_read(REG_CC_SEQ);
    const uint32_t settled = read_settled();
    uint32_t changed = 0;
    if ((slot != ctrl->slot) || (number != ctrl->number)) {
        changed |= 1U << EVENT_CTRL;
    }
    if (settled != ctrl->settled) {
        changed |= 1U << EVENT_TABLE;
    }
    return changed;
}
