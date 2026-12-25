#pragma once

/* The seam between the firmware and what runs it. It is the same in both builds:
 * the native build links it to the device model, the RV32 build to
 * firmware/rv32. */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Provided to the firmware. Only `hal` calls these. A call is one device access.
 * It does not return if the CPU restarts at this access, so nothing after it may
 * be needed to leave the device in a legal state. */
uint32_t device_read32(uint32_t address);
void device_write32(uint32_t address, uint32_t value);

/* Provided by the firmware.
 *
 * firmware_start runs the start sequence. It is called first after every CPU
 * start and relies on nothing in the state structure. */
void firmware_start(void);

/* Runs one pass of the loop and returns whether a handler ran. After `false` the
 * CPU waits until EV_PENDING is not 0, and then the next pass follows. */
[[nodiscard]] bool firmware_pass(void);

/* The state structure of FWK-01. It is overwritten with a pattern before each
 * start, and later saved, compared and restored between passes, byte by byte.
 * firmware_start therefore writes every byte, padding included. */
struct firmware_memory {
    void* data;
    size_t size;
};
struct firmware_memory firmware_state(void);

#ifdef __cplusplus
}
#endif
