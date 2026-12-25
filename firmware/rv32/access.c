/* The device accesses of the RV32 build. */

#include "interface/firmware_port.h"

uint32_t device_read32(uint32_t address) { return *(const volatile uint32_t*)address; }

void device_write32(uint32_t address, uint32_t value) { *(volatile uint32_t*)address = value; }
