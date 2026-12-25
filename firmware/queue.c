#include "firmware/queue.h"

#include "firmware/hal.h"
#include "interface/registers.h"

static struct queue_level read_level(uint32_t queue) {
    const uint32_t base = REG_QUEUE_BASE + (queue * REG_QUEUE_STRIDE);
    struct queue_level level = {0};
    level.state = hal_read(base + REG_Q_STATE);
    level.host = hal_read(base + REG_Q_HOST);
    return level;
}

void queue_serve(struct queue_state* queues, bool software_pending) {
    uint32_t selected = hal_read(REG_QUEUE_PENDING);
    if (software_pending) {
        selected = (1U << queues->count) - 1U;
    }
    /* DEV-05: a change after this write sets the bit again. */
    hal_write(REG_QUEUE_PENDING, selected);
    for (uint32_t queue = 0; queue < queues->count; queue++) {
        if ((selected & (1U << queue)) != 0U) {
            queues->served[queue] = read_level(queue);
        }
    }
}

uint32_t queue_changed(const struct queue_state* queues) {
    uint32_t changed = 0;
    for (uint32_t queue = 0; queue < queues->count; queue++) {
        const struct queue_level* served = &queues->served[queue];
        const struct queue_level level = read_level(queue);
        if ((level.state != served->state) || (level.host != served->host)) {
            changed |= 1U << queue;
        }
    }
    return changed;
}
