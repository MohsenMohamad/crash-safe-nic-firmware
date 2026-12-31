#include "firmware/core.h"

#include <stddef.h>
#include <string.h>

#include "firmware/hal.h"
#include "firmware/health.h"
#include "interface/firmware_port.h"
#include "interface/registers.h"

enum : uint32_t {
    SWEEP_PERIOD_US = 10'000,    /* LOP-05 */
    SWEEP_AGE_LIMIT_US = 50'000, /* LOP-06 */
};

/* Trace record 2 is written at every service of these. */
enum : uint32_t { TRACED_EVENTS = (1U << EVENT_FATAL) | (1U << EVENT_HOST) | (1U << EVENT_LINK) };

/* Values of FW_STATE. */
enum : uint32_t {
    FIRMWARE_READY = 1,
    FIRMWARE_FAILED = 2,
};

/* FWK-01 asks for exactly one object of this kind. */
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables)
static struct core_state state;

struct firmware_memory firmware_state(void) {
    return (struct firmware_memory){.data = &state, .size = sizeof state};
}

/* Each comment says why nothing but the kind of a word counts. No other word takes new
 * values forever: it holds a level that was read, a choice between states, or a part of a
 * command. A word without a meaning holds 0, and a word next to it says so. */
static const struct firmware_word VARYING_WORDS[] = {
    /* The number of a pass only decides whether the pass rotates (LOP-02). */
    {.offset = offsetof(struct core_state, pending.runs),
     .kind = FIRMWARE_WORD_CYCLE,
     .period = PENDING_ROTATION},
    /* No decision reads it. It is the place of the next record and the count in the header. */
    {.offset = offsetof(struct core_state, trace.count), .kind = FIRMWARE_WORD_CYCLE, .period = 1},
    /* Compared with the clock, by the firmware and by the timer that it arms. Once the
     * deadline is over, the next call acts, no matter how late. Without a visit, `state` next
     * to the word is 0 and nobody reads it. */
    {.offset = offsetof(struct core_state, queue.visits[0].since),
     .kind = FIRMWARE_WORD_DUE,
     .period = QUEUE_DMA_DEADLINE_US},
    {.offset = offsetof(struct core_state, queue.visits[1].since),
     .kind = FIRMWARE_WORD_DUE,
     .period = QUEUE_DMA_DEADLINE_US},
    {.offset = offsetof(struct core_state, queue.visits[2].since),
     .kind = FIRMWARE_WORD_DUE,
     .period = QUEUE_DMA_DEADLINE_US},
    {.offset = offsetof(struct core_state, queue.visits[3].since),
     .kind = FIRMWARE_WORD_DUE,
     .period = QUEUE_DMA_DEADLINE_US},
    {.offset = offsetof(struct core_state, queue.visits[4].since),
     .kind = FIRMWARE_WORD_DUE,
     .period = QUEUE_DMA_DEADLINE_US},
    {.offset = offsetof(struct core_state, queue.visits[5].since),
     .kind = FIRMWARE_WORD_DUE,
     .period = QUEUE_DMA_DEADLINE_US},
    {.offset = offsetof(struct core_state, queue.visits[6].since),
     .kind = FIRMWARE_WORD_DUE,
     .period = QUEUE_DMA_DEADLINE_US},
    {.offset = offsetof(struct core_state, queue.visits[7].since),
     .kind = FIRMWARE_WORD_DUE,
     .period = QUEUE_DMA_DEADLINE_US},
    {.offset = offsetof(struct core_state, queue.visits[8].since),
     .kind = FIRMWARE_WORD_DUE,
     .period = QUEUE_DMA_DEADLINE_US},
    /* Compared with CC_SEQ by the sweep. A CTRL pass replaces it before it is used. */
    {.offset = offsetof(struct core_state, ctrl.number), .kind = FIRMWARE_WORD_NUMBER},
    /* Compared with CC_SEQ. CC_DONE gets it only in a pass that found both equal. While
     * `waits` is CTRL_IDLE nobody reads it. */
    {.offset = offsetof(struct core_state, ctrl.execution.number), .kind = FIRMWARE_WORD_NUMBER},
    /* Its age decides whether the watchdog is fed, and nothing else. */
    {.offset = offsetof(struct core_state, last_sweep),
     .kind = FIRMWARE_WORD_AGE,
     .period = SWEEP_AGE_LIMIT_US},
    /* Compared with the clock like a deadline. The word is the due time itself. How late a
     * sweep runs only moves the due time of the next one. */
    {.offset = offsetof(struct core_state, next_sweep), .kind = FIRMWARE_WORD_DUE, .period = 0},
};
static_assert(QUEUE_MAX == 9, "one row for each visit");

struct firmware_words firmware_varying_words(void) {
    return (struct firmware_words){
        .words = VARYING_WORDS,
        .count = (sizeof VARYING_WORDS) / (sizeof VARYING_WORDS[0]),
    };
}

/* The timer fires on arming if the time is already reached (DEV-01). The compare
 * value comes first, so an armed timer always has the right one. If the CPU stops
 * between the writes, the next start arms the timer again. */
static void arm_timer(void) {
    hal_write(REG_TIMER_CMP, queue_earliest_due(&state.queue, state.next_sweep));
    hal_write(REG_TIMER_ON, 1);
}

/* The numbers are the steps of docs/spec/firmware.md, "Start". No step relies on
 * an earlier start having reached any point: the CPU start sets every pending
 * bit except TIMER (DEV-06), step 4 sets the software bits of all events, and
 * the trace repairs its header. */
void firmware_start(void) {
    (void)memset(&state, 0, sizeof state);

    /* 1 */
    if (!dev_check_hardware(&state.sizes)) {
        hal_write(REG_FW_STATE, FIRMWARE_FAILED);
        return;
    }
    state.queue.count = (2U * state.sizes.pairs) + 1U;
    const uint32_t start_time = hal_read(REG_TIME_US);

    /* 2 */
    trace_start(&state.trace);
    const uint32_t cause = hal_read(REG_START_CAUSE);
    trace_record(&state.trace, start_time, TRACE_START, (uint16_t)cause);

    /* 3 */
    dev_offer_features();

    /* 4 */
    state.last_sweep = start_time;
    state.next_sweep = start_time + SWEEP_PERIOD_US;
    arm_timer();
    pending_start(&state.pending);

    /* 6 */
    hal_write(REG_FW_STATE, FIRMWARE_READY);
}

/* LOP-05. Before an event is served for the first time after a start, its
 * software-pending bit is still set. What the sweep finds then changes nothing.
 * `host` is the HOST_STATE of this pass. Returns the queues that are stuck. */
static uint32_t sweep(uint32_t host) {
    uint32_t changed = health_changed_events();
    changed |= dev_changed_events(&state.dev, host);
    changed |= ctrl_changed_events(&state.ctrl, state.dev.reset_waits);
    changed |= mgmt_changed_events(&state.mgmt);
    const struct queue_findings queues = queue_sweep(&state.queue, dev_is_reset_requested(host));

    /* The pending bits are read after every level. In the other order, a change
     * between the two reads would look like a lost event. */
    const uint32_t pending = hal_read(REG_EV_PENDING);
    const uint32_t pending_queues = hal_read(REG_QUEUE_PENDING);
    uint32_t lost = changed & ~pending;
    /* Queue by queue, so that a pending queue does not hide the loss of another. */
    if ((queues.changed & ~pending_queues) != 0U) {
        lost |= 1U << EVENT_QUEUE;
    }
    pending_raise(&state.pending, lost);
    return queues.stuck;
}

/* The end of every pass that reconciles queues. `host` is its HOST_STATE. */
static void continue_reset(uint32_t host, uint32_t now) {
    if (dev_is_reset_requested(host)) {
        /* What it reads belongs to no service of TABLE. */
        (void)dev_continue_reset(&state.dev, &state.queue, ctrl_read_settled(), &state.trace, now);
    }
}

static void serve_host(uint32_t now) {
    const uint32_t host = dev_serve_host(&state.dev);
    const struct queue_permit permit = dev_read_permit(host);
    queue_reconcile(&state.queue, QUEUE_ALL, &permit, &state.trace, now);
    continue_reset(host, now);
}

static void serve_queue(bool software_pending, uint32_t now) {
    const uint32_t selected = queue_clear(&state.queue, software_pending);
    const uint32_t host = dev_read_host();
    const struct queue_permit permit = dev_read_permit(host);
    queue_serve(&state.queue, selected, &permit, &state.trace, now);
    continue_reset(host, now);
}

/* A waiting command goes first. The reset takes over the level that the command read, so
 * that it never gets past a command that found the old generation still in use. */
static void serve_table(uint32_t now) {
    ctrl_serve_table(&state.ctrl, &state.sizes, &state.trace, now);
    if (state.dev.reset_waits != 0U) {
        state.ctrl.settled =
            dev_continue_reset(&state.dev, &state.queue, state.ctrl.settled, &state.trace, now);
    }
}

static void serve_timer(uint32_t now) {
    bool wanted = pending_take_sweep_request(&state.pending);
    if (hal_time_reached(now, state.next_sweep)) {
        /* Counted from the due time. An early sweep does not get here. */
        state.next_sweep += SWEEP_PERIOD_US;
        wanted = true;
    }
    /* One read of HOST_STATE for the sweep and for all calls of the reconciler. */
    uint32_t queues = queue_overdue(&state.queue, now);
    uint32_t host = 0;
    if (wanted) {
        host = dev_read_host();
        queues |= sweep(host);
        state.last_sweep = now;
    }
    if (queues != 0U) {
        if (!wanted) {
            host = dev_read_host();
        }
        const struct queue_permit permit = dev_read_permit(host);
        queue_reconcile(&state.queue, queues, &permit, &state.trace, now);
        continue_reset(host, now);
    }
    /* Also when nothing was due: the clear can have erased a timer that fired
     * just before it. */
    arm_timer();
}

/* DEV-05: the event is cleared first, and its handler reads the level afterwards.
 * If the CPU stops in between, the next start sets the bit again. */
static void serve(uint32_t event, uint32_t now) {
    const uint32_t bit = 1U << event;
    const bool software_pending = pending_drop(&state.pending, event);
    /* The bit of QUEUE is read-only. Its handler clears QUEUE_PENDING instead. */
    if (event != EVENT_QUEUE) {
        hal_write(REG_EV_PENDING, bit);
    }
    if ((TRACED_EVENTS & bit) != 0U) {
        trace_record(&state.trace, now, TRACE_SERVED, (uint16_t)event);
    }
    switch (event) {
        case EVENT_FATAL:
            health_serve_fatal(&state.pending);
            break;
        case EVENT_HOST:
            serve_host(now);
            break;
        case EVENT_QUEUE:
            serve_queue(software_pending, now);
            break;
        case EVENT_CTRL:
            ctrl_serve_command(&state.ctrl, &state.sizes, &state.trace, now);
            break;
        case EVENT_TABLE:
            serve_table(now);
            break;
        case EVENT_TIMER:
            serve_timer(now);
            break;
        case EVENT_MBOX:
            mgmt_serve_request(&state.mgmt);
            break;
        case EVENT_LINK:
        default: /* pending_select returns nothing beyond LINK. */
            dev_serve_link(&state.dev);
            break;
    }
}

/* LOP-06. The difference stays right when the time wraps. */
static void feed_watchdog(uint32_t now) {
    if ((now - state.last_sweep) < SWEEP_AGE_LIMIT_US) {
        hal_write(REG_WDOG_FEED, 1);
    }
}

bool firmware_pass(void) {
    if (state.queue.count == 0U) {
        /* Step 1 of the start failed: nothing but this, and without LOP-06. */
        hal_write(REG_WDOG_FEED, 1);
        return false;
    }
    const uint32_t hardware = hal_read(REG_EV_PENDING);
    /* The pass time. It follows EV_PENDING, so a timer that is seen there has its
     * time reached here. */
    const uint32_t now = hal_read(REG_TIME_US);
    const uint32_t events = hardware | state.pending.events;
    const bool any = events != 0U;
    if (any) {
        const uint32_t event = pending_next(&state.pending, events);
        serve(event, now);
    }
    feed_watchdog(now);
    return any;
}
