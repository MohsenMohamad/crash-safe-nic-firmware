/* Two functions that call each other: the stack depth has no limit. */

#include "interface/firmware_port.h"

static uint32_t odd(uint32_t number);

[[gnu::noinline]] static uint32_t even(uint32_t number) {
    return (number == 0U) ? 1U : (odd(number - 1U) ^ device_read32(number));
}

[[gnu::noinline]] static uint32_t odd(uint32_t number) {
    return (number == 0U) ? 0U : (even(number - 1U) + device_read32(number));
}

void firmware_start(void) {}
bool firmware_pass(void) { return even(device_read32(0)) != 0U; }
