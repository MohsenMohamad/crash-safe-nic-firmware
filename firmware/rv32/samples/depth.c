/* Seventeen nested calls. Each frame is within 256 bytes, their sum is above
 * 4,096 bytes. */

#include "interface/firmware_port.h"

/* A frame of 60 words, the saved registers and the padding. */
#define LEVEL(name, next)                                          \
    [[gnu::noinline]] static uint32_t name(uint32_t seed) {        \
        volatile uint32_t frame[60] = {0};                         \
        frame[seed % 60U] = seed;                                  \
        return next(frame[(seed + 1U) % 60U]) + frame[seed % 60U]; \
    }

LEVEL(level17, device_read32)
LEVEL(level16, level17)
LEVEL(level15, level16)
LEVEL(level14, level15)
LEVEL(level13, level14)
LEVEL(level12, level13)
LEVEL(level11, level12)
LEVEL(level10, level11)
LEVEL(level09, level10)
LEVEL(level08, level09)
LEVEL(level07, level08)
LEVEL(level06, level07)
LEVEL(level05, level06)
LEVEL(level04, level05)
LEVEL(level03, level04)
LEVEL(level02, level03)
LEVEL(level01, level02)

void firmware_start(void) {}
bool firmware_pass(void) { return level01(device_read32(0)) != 0U; }
