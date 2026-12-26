/* One write is left out. */

#include "planted.h"

void __wrap_device_write32(uint32_t address, uint32_t value) {
    if (address != HOST_STATUS) {
        __real_device_write32(address, value);
    }
}
