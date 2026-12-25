#pragma once

/* The management mailbox. */

#include <stdint.h>

struct mgmt_state {
    uint32_t slot; /* MB_STATE, as the last service of MBOX read it */
};

void mgmt_serve_request(struct mgmt_state* mgmt);

/* Reads the level of MBOX. Returns its event bit if the level differs from the
 * last service, otherwise 0. */
[[nodiscard]] uint32_t mgmt_changed_events(const struct mgmt_state* mgmt);
