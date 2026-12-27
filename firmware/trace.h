#pragma once

/* The trace in retained RAM, which a reader finds intact after a CPU restart
 * (TRC-01). */

#include <stdint.h>

enum trace_code : uint8_t {
    TRACE_START = 1,     /* Argument: START_CAUSE */
    TRACE_SERVED = 2,    /* Argument: event */
    TRACE_QUEUE = 3,     /* Argument: queue command */
    TRACE_COMMAND = 4,   /* Argument: class * 256 + command */
    TRACE_COMPLETED = 5, /* Argument: status */
    TRACE_RESET = 6,     /* No argument */
};

struct trace_state {
    uint32_t count; /* Records written, as in the header */
};

/* Makes the header valid and continues behind the records that are there. */
void trace_start(struct trace_state* trace);

/* Appends one record that names no queue. `time` is the pass time, or the start
 * time in the record TRACE_START. */
void trace_record(struct trace_state* trace, uint32_t time, enum trace_code code,
                  uint16_t argument);

/* Appends the record TRACE_QUEUE, which names its queue. */
void trace_queue_command(struct trace_state* trace, uint32_t time, uint32_t queue,
                         uint32_t command);
