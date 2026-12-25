/* A state that does not fit into the RAM beside the code and the stack. */

#include "interface/firmware_port.h"

static uint32_t state[(124U * 1024U) / sizeof(uint32_t)];

void firmware_start(void) {}

bool firmware_pass(void) {
    state[device_read32(0) % 1024U]++;
    return false;
}
