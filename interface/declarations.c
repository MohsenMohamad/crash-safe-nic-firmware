/* Compiles the C headers as C. declarations.cpp compiles all of them as C++. */
#include "interface/firmware_port.h"
#include "interface/firmware_units.h"
#include "interface/registers.h"

static_assert(REG_QUEUE_BASE + (9 * REG_QUEUE_STRIDE) <= 0x500, "queues end before the counters");
static_assert(EVENT_COUNT == EVENT_LINK + 1, "one bit for each event");
