/* One write goes to the register behind the right one. */

#include "planted.h"

void __wrap_device_write32(uint32_t address, uint32_t value) {
    __real_device_write32((address == HOST_STATUS) ? (address + 4U) : address, value);
}
