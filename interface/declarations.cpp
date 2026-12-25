#include "interface/firmware_port.h"
#include "interface/firmware_units.h"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"

static_assert(REG_QUEUE_BASE + (9 * REG_QUEUE_STRIDE) <= 0x500, "queues end before the counters");
static_assert(EVENT_COUNT == EVENT_LINK + 1, "one bit for each event");
