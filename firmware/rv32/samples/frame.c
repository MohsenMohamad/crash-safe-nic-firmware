/* One function with a frame above 256 bytes. */

#include "interface/firmware_port.h"

void firmware_start(void) {}

bool firmware_pass(void) {
    volatile uint32_t frame[64] = {0};
    frame[device_read32(0) % 64U] = 1;
    return frame[device_read32(4) % 64U] != 0U;
}
