/* A variable with an initial value, which a CPU restart would not restore. */

#include "interface/firmware_port.h"

static uint32_t passes = 7;

void firmware_start(void) {}

bool firmware_pass(void) {
    passes++;
    device_write32(0, passes);
    return false;
}
