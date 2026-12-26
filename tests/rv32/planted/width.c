/* One write has 16 bits. */

#include "planted.h"

void __wrap_device_write32(uint32_t address, uint32_t value) {
    if (address == HOST_STATUS) {
        *(volatile uint16_t*)address = (uint16_t)value;
        return;
    }
    __real_device_write32(address, value);
}
