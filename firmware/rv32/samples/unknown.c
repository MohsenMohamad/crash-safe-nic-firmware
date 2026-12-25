/* A division of 64 bits calls libgcc, which has no information on its frames. */

#include "interface/firmware_port.h"

void firmware_start(void) {}

bool firmware_pass(void) {
    const uint64_t dividend = ((uint64_t)device_read32(0) << 32U) | device_read32(4);
    return ((dividend / device_read32(8)) & 1U) != 0U;
}
