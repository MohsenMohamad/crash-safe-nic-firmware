#include "firmware/queue.h"

#include "firmware/hal.h"
#include "interface/registers.h"

/* Q_STATE. */
enum : uint32_t {
    STATE_DISABLED = 0,
    STATE_RUN = 1,
    STATE_STOPPING = 2,
    STATE_ABORTING = 3,
    STATE_HALTED = 4,
    STATE_ERROR = 5,
    STATE_COUNT = 6,
};

/* Q_CMD. */
enum : uint32_t {
    COMMAND_NONE = 0, /* Never written */
    COMMAND_START = 1,
    COMMAND_STOP = 2,
    COMMAND_ABORT = 3,
    COMMAND_RESUME = 4,
    COMMAND_RELEASE = 5,
    COMMAND_FORCE = 6,
};

enum : uint32_t {
    HOST_ENABLED = 1U << 0U,  /* Q_HOST */
    RATE_DIVISOR = 1024,      /* The floor f of docs/spec/qos.md is LINK_RATE / 1,024 */
    START_BURST = 3036,       /* QRC-04: two frames of 1,518 bytes */
    DMA_DEADLINE_US = 20'000, /* Of a visit, and the largest healthy Q_AGE_US */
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

/* QRC-04, before a command that leads to RUN. There is no policy yet, so its upper limit x
 * is its default, which is above every f. */
static void set_rate(uint32_t queue, uint32_t link_rate) {
    if (is_transmit(queue)) {
        hal_write(base_of(queue) + REG_Q_RATE, link_rate / RATE_DIVISOR);
        hal_write(base_of(queue) + REG_Q_BURST, START_BURST);
    }
}

/* The columns of the table of docs/spec/firmware.md, "Queue reconciler". */
enum : uint32_t {
    WANTED_RUN = 0,
    WANTED_STOPPED = 1,
    WANTED_DISABLED = 2, /* RESET_REQ is set */
    WANTED_COUNT = 3,
};

/* The commands of this table that wait for no deadline. */
static const uint32_t COMMANDS[STATE_COUNT][WANTED_COUNT] = {
    [STATE_DISABLED] = {COMMAND_START, COMMAND_NONE, COMMAND_NONE},
    [STATE_RUN] = {COMMAND_NONE, COMMAND_STOP, COMMAND_ABORT},
    [STATE_STOPPING] = {COMMAND_NONE, COMMAND_NONE, COMMAND_ABORT},
    [STATE_ABORTING] = {COMMAND_NONE, COMMAND_NONE, COMMAND_NONE},
    [STATE_HALTED] = {COMMAND_RESUME, COMMAND_NONE, COMMAND_RELEASE},
    [STATE_ERROR] = {COMMAND_NONE, COMMAND_STOP, COMMAND_ABORT},
};

static uint32_t wanted_of(const struct queue_level* level, const struct queue_permit* permit,
                          uint32_t recovering) {
    if (permit->reset != 0U) {
        return WANTED_DISABLED;
    }
    if ((permit->may_run == 0U) || ((level->host & HOST_ENABLED) == 0U) || (recovering != 0U)) {
        return WANTED_STOPPED;
    }
    return WANTED_RUN;
}

/* A visit begins with the first call that reads its state, and no later one moves it. */
static void follow_visit(struct queue_visit* visit, uint32_t state, uint32_t now) {
    if (state == visit->state) {
        return;
    }
    *visit = (struct queue_visit){0};
    if ((state == STATE_STOPPING) || (state == STATE_ABORTING)) {
        visit->state = state;
        visit->since = now;
    }
}

static bool is_overdue(const struct queue_visit* visit, uint32_t now) {
    if (visit->state == STATE_DISABLED) {
        return false;
    }
    return hal_time_reached(now, visit->since + DMA_DEADLINE_US);
}

/* One call of the reconciler, for the level that it has read. Returns the command.
 *
 * If the queue or the host has changed since the reads, the device refuses the command
 * (R11, R13). The event of that change brings the next call. */
static uint32_t call(struct queue_state* queues, uint32_t queue, const struct queue_level* level,
                     const struct queue_permit* permit, struct trace_state* trace, uint32_t now) {
    const uint32_t bit = 1U << queue;
    if (level->state >= STATE_COUNT) {
        return COMMAND_NONE; /* The device has no such state. */
    }
    if (level->state == STATE_HALTED) {
        queues->recovering &= ~bit; /* QRC-05: this call uses the new wanted state. */
    }
    struct queue_visit* visit = &queues->visits[queue];
    follow_visit(visit, level->state, now);
    uint32_t command = COMMANDS[level->state][wanted_of(level, permit, queues->recovering & bit)];
    if (is_overdue(visit, now)) {
        command = (level->state == STATE_STOPPING) ? COMMAND_ABORT : COMMAND_FORCE;
    }
    if (command == COMMAND_NONE) {
        return command;
    }
    if ((command == COMMAND_START) || (command == COMMAND_RESUME)) {
        set_rate(queue, permit->link_rate);
    }
    hal_write(base_of(queue) + REG_Q_CMD, command);
    trace_queue_command(trace, now, queue, command);
    /* The visit is over, also after a refused command: the queue has left the state by
     * itself then. ABORTING gets a deadline of its own. */
    *visit = (struct queue_visit){0};
    return command;
}

/* Returns the level that was read last. */
static struct queue_level reconcile(struct queue_state* queues, uint32_t queue,
                                    const struct queue_permit* permit, struct trace_state* trace,
                                    uint32_t now) {
    struct queue_level level = read_level(queue);
    if (call(queues, queue, &level, permit, trace, now) == COMMAND_FORCE) {
        level = read_level(queue); /* QRC-06 */
        (void)call(queues, queue, &level, permit, trace, now);
    }
    return level;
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
            queues->served[queue] = reconcile(queues, queue, permit, trace, now);
        }
    }
}

void queue_reconcile(struct queue_state* queues, uint32_t selected,
                     const struct queue_permit* permit, struct trace_state* trace, uint32_t now) {
    for (uint32_t queue = 0; queue < queues->count; queue++) {
        if ((selected & (1U << queue)) != 0U) {
            (void)reconcile(queues, queue, permit, trace, now);
        }
    }
}

uint32_t queue_overdue(const struct queue_state* queues, uint32_t now) {
    uint32_t overdue = 0;
    for (uint32_t queue = 0; queue < queues->count; queue++) {
        if (is_overdue(&queues->visits[queue], now)) {
            overdue |= 1U << queue;
        }
    }
    return overdue;
}

/* Two times are in order if their distance is below 2^31 µs. */
uint32_t queue_earliest_due(const struct queue_state* queues, uint32_t due) {
    uint32_t earliest = due;
    for (uint32_t queue = 0; queue < queues->count; queue++) {
        const struct queue_visit* visit = &queues->visits[queue];
        if (visit->state != STATE_DISABLED) {
            const uint32_t deadline = visit->since + DMA_DEADLINE_US;
            if (hal_time_reached(earliest, deadline)) {
                earliest = deadline;
            }
        }
    }
    return earliest;
}

bool queue_are_all_disabled(const struct queue_state* queues) {
    for (uint32_t queue = 0; queue < queues->count; queue++) {
        if (hal_read(base_of(queue) + REG_Q_STATE) != STATE_DISABLED) {
            return false;
        }
    }
    return true;
}

static bool is_stuck(uint32_t queue, uint32_t state) {
    if ((state != STATE_RUN) && (state != STATE_ERROR)) {
        return false;
    }
    return hal_read(base_of(queue) + REG_Q_AGE_US) > DMA_DEADLINE_US;
}

struct queue_findings queue_sweep(struct queue_state* queues, bool is_reset) {
    struct queue_findings findings = {0};
    for (uint32_t queue = 0; queue < queues->count; queue++) {
        const struct queue_level* served = &queues->served[queue];
        const struct queue_level level = read_level(queue);
        if ((level.state != served->state) || (level.host != served->host)) {
            findings.changed |= 1U << queue;
        }
        if (!is_reset) {
            if (is_stuck(queue, level.state)) {
                findings.stuck |= 1U << queue;
            }
        }
    }
    queues->recovering |= findings.stuck;
    return findings;
}
