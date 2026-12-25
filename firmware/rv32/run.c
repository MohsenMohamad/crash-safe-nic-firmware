/* The loop around the firmware. start.S jumps here with the stack pointer set. */

#include "interface/firmware_port.h"

[[noreturn]] void run(void);

void run(void) {
    firmware_start();
    while (true) {
        const bool ran_handler = firmware_pass();
        if (!ran_handler) {
            /* Waits until EV_PENDING is not 0. */
            __asm__ volatile("wfi");
        }
    }
}
