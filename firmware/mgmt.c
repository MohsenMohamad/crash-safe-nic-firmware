#include "firmware/mgmt.h"

#include "firmware/hal.h"
#include "interface/registers.h"

void mgmt_serve_request(struct mgmt_state* mgmt) { mgmt->slot = hal_read(REG_MB_STATE); }

uint32_t mgmt_changed_events(const struct mgmt_state* mgmt) {
    const uint32_t slot = hal_read(REG_MB_STATE);
    return (slot != mgmt->slot) ? (1U << EVENT_MBOX) : 0U;
}
