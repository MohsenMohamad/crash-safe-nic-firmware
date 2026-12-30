#pragma once

/* The device as a whole: hardware check, feature offer, host state, host reset and
 * link. */

#include <stdint.h>

#include "firmware/queue.h"
#include "firmware/settings.h"
#include "firmware/trace.h"

struct dev_state {
    /* What the last service of HOST and of LINK read. */
    uint32_t host;      /* HOST_STATE */
    uint32_t link;      /* LINK_STATE */
    uint32_t link_rate; /* LINK_RATE */
    /* The reset that the host requests now. Both are 0 while there is none. */
    uint32_t defaults_committed; /* 1 after its COMMIT since the CPU start, otherwise 0 */
    uint32_t reset_waits;        /* 1 while it waits for an old generation, otherwise 0 */
};

/* Start step 1. Returns whether this firmware can run on this hardware, and only
 * then sets the sizes. Accesses are reads only. */
[[nodiscard]] bool dev_check_hardware(struct settings_sizes* sizes);

/* Start step 3, HIF-01. */
void dev_offer_features(void);

/* Reads HOST_STATE as the service of HOST and returns it. */
[[nodiscard]] uint32_t dev_serve_host(struct dev_state* dev);

/* Reads HOST_STATE in a pass of another event. */
[[nodiscard]] uint32_t dev_read_host(void);

/* Whether this value of HOST_STATE has RESET_REQ set. */
[[nodiscard]] bool dev_is_reset_requested(uint32_t host);

/* What the host wants of the queues. `host` is the HOST_STATE that this pass has read.
 * Reads FEAT_DRIVER and LINK_RATE only as far as the answer depends on them. */
[[nodiscard]] struct queue_permit dev_read_permit(uint32_t host);

/* The reset step, for a pass that found RESET_REQ set or whose reset waits. It follows
 * the last queue command of the pass. `settled` is the level of TABLE that this pass read
 * last. Returns the one that is read last after the call. */
[[nodiscard]] uint32_t dev_continue_reset(struct dev_state* dev, const struct queue_state* queues,
                                          uint32_t settled, struct trace_state* trace,
                                          uint32_t now);

/* LNK-01: shows the link state to the host. */
void dev_serve_link(struct dev_state* dev);

/* Reads the level of LINK. `host` is the level of HOST, which this pass has read. Returns
 * the bits of the events whose level differs from the last service. */
[[nodiscard]] uint32_t dev_changed_events(const struct dev_state* dev, uint32_t host);
