#include "firmware/health.h"

#include "firmware/hal.h"
#include "interface/registers.h"

void health_serve_fatal(struct pending_state* pending) {
    const uint32_t errors = hal_read(REG_ERR_STICKY);
    if (errors != 0U) {
        /* Only the bits read. Another one may have been set since. */
        hal_write(REG_ERR_STICKY, errors);
        pending_request_sweep(pending);
    }
}

uint32_t health_changed_events(void) {
    const uint32_t errors = hal_read(REG_ERR_STICKY);
    return (errors != 0U) ? (1U << EVENT_FATAL) : 0U;
}
