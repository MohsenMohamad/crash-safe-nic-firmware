#include "firmware/queue.h"

#include "firmware/hal.h"
#include "interface/registers.h"

/* Q_STATE. */
enum : uint32_t { STATE_DISABLED = 0 };

/* Q_CMD. */
enum : uint32_t { COMMAND_START = 1 };

enum : uint32_t {
    HOST_ENABLED = 1U << 0U, /* Q_HOST */
    RATE_DIVISOR = 1024,     /* The floor f of docs/spec/qos.md is LINK_RATE / 1,024 */
    START_BURST = 3036,      /* QRC-04: two frames of 1,518 bytes */
};

static uint32_t base_of(uint32_t queue) { return REG_QUEUE_BASE + (queue * REG_QUEUE_STRIDE); }

/* The control queue comes after the last pair, so its number is even. */
static bool is_transmit(uint32_t queue) { return (queue % 2U) != 0U; }

static struct queue_level read_level(uint32_t queue) {
    const uint32_t base = base_of(queue);
    struct queue_level level = {0};
    level.state = hal_read(base + REG_Q_STATE);
    level.host = hal_read(base + REG_Q_HOST);
    return level;
}

/* START, and before it the rate of a TX queue (QRC-04). There is no policy yet, so its
 * upper limit x is its default, which is above every f.
 *
 * If the queue or the host has changed since the reads, the device refuses the command
 * (R11, R13). The event of that change brings the next call. */
static void start(uint32_t queue, uint32_t link_rate, struct trace_state* trace, uint32_t now) {
    const uint32_t base = base_of(queue);
    if (is_transmit(queue)) {
        hal_write(base + REG_Q_RATE, link_rate / RATE_DIVISOR);
        hal_write(base + REG_Q_BURST, START_BURST);
    }
    hal_write(base + REG_Q_CMD, COMMAND_START);
    trace_queue_command(trace, now, queue, COMMAND_START);
}

static void reconcile(uint32_t queue, const struct queue_level* level,
                      const struct queue_permit* permit, struct trace_state* trace, uint32_t now) {
    if ((permit->may_run == 0U) || ((level->host & HOST_ENABLED) == 0U)) {
        return;
    }
    if (level->state == STATE_DISABLED) {
        start(queue, permit->link_rate, trace, now);
    }
}

uint32_t queue_clear(const struct queue_state* queues, bool software_pending) {
    uint32_t selected = hal_read(REG_QUEUE_PENDING);
    if (software_pending) {
        selected = (1U << queues->count) - 1U;
    }
    /* DEV-05: a change after this write sets the bit again. */
    hal_write(REG_QUEUE_PENDING, selected);
    return selected;
}

void queue_serve(struct queue_state* queues, uint32_t selected, const struct queue_permit* permit,
                 struct trace_state* trace, uint32_t now) {
    for (uint32_t queue = 0; queue < queues->count; queue++) {
        if ((selected & (1U << queue)) != 0U) {
            queues->served[queue] = read_level(queue);
            reconcile(queue, &queues->served[queue], permit, trace, now);
        }
    }
}

void queue_reconcile_all(const struct queue_state* queues, const struct queue_permit* permit,
                         struct trace_state* trace, uint32_t now) {
    for (uint32_t queue = 0; queue < queues->count; queue++) {
        const struct queue_level level = read_level(queue);
        reconcile(queue, &level, permit, trace, now);
    }
}

bool queue_are_all_disabled(const struct queue_state* queues) {
    for (uint32_t queue = 0; queue < queues->count; queue++) {
        if (hal_read(base_of(queue) + REG_Q_STATE) != STATE_DISABLED) {
            return false;
        }
    }
    return true;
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
