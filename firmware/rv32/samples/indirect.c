/* A call through a pointer: the call graph does not name its target. */

#include "interface/firmware_port.h"

void firmware_start(void) {}

bool firmware_pass(void) {
    void (*const volatile target)(void) = firmware_start;
    target();
    return false;
}
