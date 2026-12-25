#include "firmware/hal.h"

#include "interface/firmware_port.h"
#include "interface/registers.h"
#include "interface/settings.h"

uint32_t hal_read(uint32_t offset) { return device_read32(REGISTER_BASE + offset); }

void hal_write(uint32_t offset, uint32_t value) { device_write32(REGISTER_BASE + offset, value); }

uint32_t hal_read_retained(uint32_t offset) { return device_read32(RETAINED_BASE + offset); }

void hal_write_retained(uint32_t offset, uint32_t value) {
    device_write32(RETAINED_BASE + offset, value);
}

uint32_t hal_read_settings(uint32_t offset) { return device_read32(SETTINGS_BASE + offset); }

void hal_write_settings(uint32_t offset, uint32_t value) {
    device_write32(SETTINGS_BASE + offset, value);
}

uint32_t hal_read_command(uint32_t offset) { return device_read32(COMMAND_BASE + offset); }

/* DEV-01 asks for (i32)(now - deadline) >= 0. The difference may wrap. Its lower
 * half is what the cast calls not negative. */
bool hal_time_reached(uint32_t now, uint32_t deadline) { return (now - deadline) <= INT32_MAX; }
