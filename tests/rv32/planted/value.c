/* One bit of one value is wrong. */

#include "planted.h"

void __wrap_device_write32(uint32_t address, uint32_t value) {
    __real_device_write32(address, (address == HOST_STATUS) ? (value ^ 1U) : value);
}
