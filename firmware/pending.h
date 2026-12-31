#pragma once

/* The software-pending bits, the request for an early sweep, and the choice of
 * the event that a pass serves. */

#include <stdint.h>

#include "interface/firmware_units.h"

/* LOP-02: every pass whose number is a multiple of this rotates. */
enum : uint32_t { PENDING_ROTATION = 4 };

struct pending_state {
    uint32_t events;          /* Software-pending bits, numbered as in EV_PENDING */
    uint32_t sweep_requested; /* 0 or 1 */
    uint32_t runs;            /* Passes since the CPU start that ran a handler */
    uint32_t rotated;         /* Event of the last rotating pass */
};

/* Start step 4: every event is pending. */
void pending_start(struct pending_state* pending);

/* Selects the event of this pass and counts the pass. `events` holds the
 * hardware and the software bits and is not 0. */
[[nodiscard]] uint32_t pending_next(struct pending_state* pending, uint32_t events);

/* Drops the software-pending bit of an event and returns whether it was set. */
[[nodiscard]] bool pending_drop(struct pending_state* pending, uint32_t event);

/* Sets the software-pending bits of these events. */
void pending_raise(struct pending_state* pending, uint32_t events);

/* Asks for an early sweep: the request, and a TIMER pass that finds it. */
void pending_request_sweep(struct pending_state* pending);

/* Withdraws the request for an early sweep and returns whether there was one. */
[[nodiscard]] bool pending_take_sweep_request(struct pending_state* pending);
