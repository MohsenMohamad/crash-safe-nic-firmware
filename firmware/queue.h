#pragma once

/* The virtqueues. */

#include <stdint.h>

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

/* Clears and serves the pending queues, or every queue if the software-pending
 * bit of QUEUE was set. */
void queue_serve(struct queue_state* queues, bool software_pending);

/* Reads the levels of every queue. Returns one bit for each queue that differs
 * from its last service. */
[[nodiscard]] uint32_t queue_changed(const struct queue_state* queues);
