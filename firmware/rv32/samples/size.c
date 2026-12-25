/* Constants that make the image larger than its limit, but not than the RAM. */

#include "interface/firmware_port.h"

static const uint32_t table[65'472U / sizeof(uint32_t)] = {1};

void firmware_start(void) {}
bool firmware_pass(void) { return table[device_read32(0) % 1024U] != 0U; }
