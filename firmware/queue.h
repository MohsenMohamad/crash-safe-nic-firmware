#pragma once

/* The virtqueues: what their last service read, and the reconciler, which compares
 * the wanted with the actual state of a queue (QRC-01). */

#include <stdint.h>

#include "firmware/trace.h"

enum : uint32_t {
    QUEUE_MAX_PAIRS = 4,
    QUEUE_MAX = (2 * QUEUE_MAX_PAIRS) + 1, /* RX and TX of each pair, control queue */
    QUEUE_DMA_DEADLINE_US = 20'000,        /* Of a visit, and the largest healthy Q_AGE_US */
};

struct queue_level {
    uint32_t state; /* Q_STATE */
    uint32_t host;  /* Q_HOST */
};

/* One visit of STOPPING or ABORTING. Its deadline is QUEUE_DMA_DEADLINE_US after `since`. */
struct queue_visit {
    uint32_t state; /* Its Q_STATE. 0 if the queue is on no such visit */
    uint32_t since; /* Pass time of the first call that read this state. 0 without a visit */
};

struct queue_state {
    uint32_t count;                       /* Virtqueues of this hardware, at most QUEUE_MAX */
    uint32_t recovering;                  /* One bit for each queue under recovery (QRC-05) */
    struct queue_level served[QUEUE_MAX]; /* What the last service of each queue read */
    struct queue_visit visits[QUEUE_MAX]; /* What the calls of the reconciler have seen */
};

/* What all calls of the reconciler in one pass share. `dev` reads it before the first
 * Q_STATE of the pass. */
struct queue_permit {
    uint32_t reset;     /* 1 if RESET_REQ is set, otherwise 0 */
    uint32_t may_run;   /* 1 if a host-enabled queue is wanted in RUN, otherwise 0 */
    uint32_t link_rate; /* LINK_RATE. 0 if no queue may run */
};

/* Step 2 of the loop for QUEUE: clears the pending queues, or every queue if the
 * software-pending bit of QUEUE was set. Returns them, one bit each. */
[[nodiscard]] uint32_t queue_clear(const struct queue_state* queues, bool software_pending);

/* Serves these queues: reads their levels and reconciles them. `now` is the pass time. */
void queue_serve(struct queue_state* queues, uint32_t selected, const struct queue_permit* permit,
                 struct trace_state* trace, uint32_t now);

/* For `selected` below. */
enum : uint32_t { QUEUE_ALL = UINT32_MAX };

/* Reconciles these queues in a pass of another event. What it reads is no service of
 * QUEUE, whose pending bits stay as they are. */
void queue_reconcile(struct queue_state* queues, uint32_t selected,
                     const struct queue_permit* permit, struct trace_state* trace, uint32_t now);

/* The queues whose deadline is over at this pass time, one bit each. */
[[nodiscard]] uint32_t queue_overdue(const struct queue_state* queues, uint32_t now);

/* The earliest of `due` and all deadlines. */
[[nodiscard]] uint32_t queue_earliest_due(const struct queue_state* queues, uint32_t due);

/* Reads Q_STATE of every queue, until one is not DISABLED. */
[[nodiscard]] bool queue_are_all_disabled(const struct queue_state* queues);

/* What a sweep finds, one bit for each queue. */
struct queue_findings {
    uint32_t changed; /* Its level differs from its last service */
    uint32_t stuck;   /* Its DMA is stuck */
};

/* Reads the levels of every queue, and unless a reset is requested the age of its DMA.
 * The stuck queues are under recovery from now on. The same pass has to reconcile them. */
[[nodiscard]] struct queue_findings queue_sweep(struct queue_state* queues, bool is_reset);
