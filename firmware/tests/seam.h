#pragma once

/* The access functions of interface/firmware_port.h, in C, so that a CPU stop can
 * leave the firmware by a jump that crosses C frames only. */

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Provided by the scripted device. They return whether the CPU goes on. */
[[nodiscard]] bool scripted_read(void* device, uint32_t address, uint32_t* value);
[[nodiscard]] bool scripted_write(void* device, uint32_t address, uint32_t value);

/* Run the start sequence, or one pass, on this device. They return false if the
 * CPU stopped. */
[[nodiscard]] bool seam_start(void* device);
[[nodiscard]] bool seam_pass(void* device, bool* ran_handler);

#ifdef __cplusplus
}
#endif
