#pragma once

/* All mutable state of the firmware (FWK-01). `core` owns it and hands each
 * module its part. It implements interface/firmware_port.h. */

#include <stdint.h>

/* States are compared byte by byte, and a store to a member may change padding.
 * So there is none, here and in the structures of the modules: every member is a
 * uint32_t, and the first one that needs padding does not compile. */
#pragma GCC diagnostic push
#pragma GCC diagnostic error "-Wpadded"

#include "firmware/ctrl.h"
#include "firmware/dev.h"
#include "firmware/mgmt.h"
#include "firmware/pending.h"
#include "firmware/queue.h"
#include "firmware/settings.h"
#include "firmware/trace.h"

struct core_state {
    struct pending_state pending;
    struct trace_state trace;
    struct settings_sizes sizes; /* As start step 1 checked them */
    struct queue_state queue;    /* `count` is 0 after a failed hardware check */
    struct ctrl_state ctrl;
    struct dev_state dev;
    struct mgmt_state mgmt;
    uint32_t last_sweep; /* Pass time of the last sweep. The CPU start counts as one */
    uint32_t next_sweep; /* When the next regular sweep is due */
};

#pragma GCC diagnostic pop
