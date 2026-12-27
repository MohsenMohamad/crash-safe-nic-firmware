#pragma once

/* The virtqueues: what their last service read, and the reconciler, which compares
 * the wanted with the actual state of a queue (QRC-01). */

#include <stdint.h>

#include "firmware/trace.h"

enum : uint32_t {
    QUEUE_MAX_PAIRS = 4,
    QUEUE_MAX = (2 * QUEUE_MAX_PAIRS) + 1, /* RX and TX of each pair, control queue */
};

struct queue_level {
    uint32_t state; /* Q_STATE */
    uint32_t host;  /* Q_HOST */
};

struct queue_state {
    uint32_t count;                       /* Virtqueues of this hardware, at most QUEUE_MAX */
    struct queue_level served[QUEUE_MAX]; /* What the last service of each queue read */
};

/* What all calls of the reconciler in one pass share. `dev` reads it before the first
 * Q_STATE of the pass. */
struct queue_permit {
    uint32_t may_run;   /* 1 if a host-enabled queue is wanted in RUN, otherwise 0 */
    uint32_t link_rate; /* LINK_RATE. 0 if no queue may run */
};

/* Step 2 of the loop for QUEUE: clears the pending queues, or every queue if the
 * software-pending bit of QUEUE was set. Returns them, one bit each. */
[[nodiscard]] uint32_t queue_clear(const struct queue_state* queues, bool software_pending);

/* Serves these queues: reads their levels and reconciles them. `now` is the pass time. */
void queue_serve(struct queue_state* queues, uint32_t selected, const struct queue_permit* permit,
                 struct trace_state* trace, uint32_t now);

/* Reconciles every queue in a pass of another event. What it reads is no service of
 * QUEUE, whose pending bits stay as they are. */
void queue_reconcile_all(const struct queue_state* queues, const struct queue_permit* permit,
                         struct trace_state* trace, uint32_t now);

/* Reads Q_STATE of every queue, until one is not DISABLED. */
[[nodiscard]] bool queue_are_all_disabled(const struct queue_state* queues);

/* Reads the levels of every queue. Returns one bit for each queue that differs
 * from its last service. */
[[nodiscard]] uint32_t queue_changed(const struct queue_state* queues);
