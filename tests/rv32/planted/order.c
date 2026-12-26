/* The timer is armed before it has its new time. */

#include "planted.h"

void __wrap_device_write32(uint32_t address, uint32_t value) {
    static uint32_t time;
    if (address == (REGISTER_BASE + REG_TIMER_CMP)) {
        time = value;
        return;
    }
    __real_device_write32(address, value);
    if (address == (REGISTER_BASE + REG_TIMER_ON)) {
        __real_device_write32(REGISTER_BASE + REG_TIMER_CMP, time);
    }
}
