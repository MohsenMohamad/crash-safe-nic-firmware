#include "firmware/trace.h"

#include "firmware/hal.h"
#include "interface/registers.h"

/* docs/spec/management.md, "Retained RAM layout". */
enum : uint32_t {
    HEADER_MAGIC = 0x0FF8,
    HEADER_COUNT = 0x0FFC,
    RECORDS = 0x1000,
    RECORD_COUNT = 256,
    RECORD_SIZE = 8,
    MAGIC = 0x54524143,
    NO_QUEUE = 0xFF,
};
static_assert(RECORDS + (RECORD_COUNT * RECORD_SIZE) <= RETAINED_SIZE, "the trace fits");

/* The CPU can stop after each write. Until the magic is there, the next start
 * finds a wrong one and repairs the header again. The magic therefore comes
 * last, when the count is right. */
void trace_start(struct trace_state* trace) {
    const uint32_t magic = hal_read_retained(HEADER_MAGIC);
    if (magic != MAGIC) {
        hal_write_retained(HEADER_COUNT, 0);
        hal_write_retained(HEADER_MAGIC, MAGIC);
    }
    trace->count = hal_read_retained(HEADER_COUNT);
}

/* The count comes last. If the CPU stops before it, the header does not include
 * the unfinished record, and the next record takes its place. */
static void append(struct trace_state* trace, uint32_t time, uint32_t code_queue_argument) {
    /* The count wraps at 2^32, which is a multiple of the number of records. */
    const uint32_t record = RECORDS + ((trace->count % RECORD_COUNT) * RECORD_SIZE);
    hal_write_retained(record, time);
    hal_write_retained(record + 4U, code_queue_argument);
    trace->count++;
    hal_write_retained(HEADER_COUNT, trace->count);
}

void trace_record(struct trace_state* trace, uint32_t time, enum trace_code code,
                  uint16_t argument) {
    append(trace, time, (uint32_t)code | (NO_QUEUE << 8U) | ((uint32_t)argument << 16U));
}

void trace_queue_command(struct trace_state* trace, uint32_t time, uint32_t queue,
                         uint32_t command) {
    append(trace, time, (uint32_t)TRACE_QUEUE | (queue << 8U) | (command << 16U));
}
