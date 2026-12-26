#pragma once

/* `ld --wrap` gives these names their meaning: the firmware calls the first one when it
 * means device_write32, and the second one is the real device_write32. */

#include <stdint.h>

#include "interface/registers.h"

void __wrap_device_write32(uint32_t address, uint32_t value);
void __real_device_write32(uint32_t address, uint32_t value);

/* The write that most faults change: the last one of a LINK pass before the watchdog. */
enum : uint32_t { HOST_STATUS = REGISTER_BASE + REG_HOST_STATUS };
