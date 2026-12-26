/* An endless loop without a device access. */

#include "planted.h"

void __wrap_device_write32(uint32_t address, uint32_t value) {
    if (address == HOST_STATUS) {
        while (true) {
        }
    }
    __real_device_write32(address, value);
}
