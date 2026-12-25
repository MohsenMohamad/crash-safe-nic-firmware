#include "firmware/pending.h"

#include "interface/registers.h"

enum : uint32_t {
    ALL_EVENTS = (1U << EVENT_COUNT) - 1U,
    ROTATING_PERIOD = 16, /* LOP-02 */
};

/* The count wraps at 2^32, which is a multiple of the period. */
static bool is_rotating(uint32_t run) { return (run % ROTATING_PERIOD) == 0U; }

uint32_t pending_select(uint32_t pending, uint32_t run, uint32_t rotated) {
    uint32_t event = EVENT_FATAL;
    if (is_rotating(run)) {
        event = (rotated + 1U) % EVENT_COUNT;
    }
    /* When all others are clear, the last one must be the pending one. */
    for (uint32_t cleared = 1; (cleared < EVENT_COUNT) && ((pending & (1U << event)) == 0U);
         cleared++) {
        event = (event + 1U) % EVENT_COUNT;
    }
    return event;
}

void pending_start(struct pending_state* pending) {
    pending->events = ALL_EVENTS;
    pending->sweep_requested = 0;
    pending->runs = 0;
    pending->rotated = EVENT_LINK; /* So the first rotating pass begins with FATAL. */
}

uint32_t pending_next(struct pending_state* pending, uint32_t events) {
    pending->runs++;
    const uint32_t event = pending_select(events, pending->runs, pending->rotated);
    if (is_rotating(pending->runs)) {
        pending->rotated = event;
    }
    return event;
}

bool pending_drop(struct pending_state* pending, uint32_t event) {
    const uint32_t bit = 1U << event;
    const bool was_set = (pending->events & bit) != 0U;
    pending->events &= ~bit;
    return was_set;
}

void pending_raise(struct pending_state* pending, uint32_t events) { pending->events |= events; }

void pending_request_sweep(struct pending_state* pending) {
    pending->sweep_requested = 1;
    pending_raise(pending, 1U << EVENT_TIMER);
}

bool pending_take_sweep_request(struct pending_state* pending) {
    const bool requested = pending->sweep_requested != 0U;
    pending->sweep_requested = 0;
    return requested;
}
