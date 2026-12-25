#pragma once

/* The CPU of the native build: it runs the firmware as C functions and leaves
 * them when the CPU restarts.
 *
 * A restart leaves by longjmp from device_read32 or device_write32 to
 * native_cpu_start or native_cpu_pass. All four are in native_cpu.c, and between
 * them are firmware functions only. So every frame that the jump skips is a C
 * frame. The C++ call that found the restart has returned before the jump. */

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct native_answer {
    uint32_t value;     /* Of a read. */
    bool cpu_restarted; /* The firmware must not run on. */
};

/* Provided by machine.cpp, where it is `noexcept`: an exception must not enter C
 * code. `machine` is the argument of the running native_cpu_start or
 * native_cpu_pass. */
[[nodiscard]] struct native_answer native_machine_access(void* machine, uint32_t address,
                                                         uint32_t value, bool write)
#ifdef __cplusplus
    noexcept
#endif
    ;

/* Run firmware_start and firmware_pass. A CPU restart cuts them off, which the
 * machine knows already. The result is that of firmware_pass, and has no meaning
 * after a restart. */
void native_cpu_start(void* machine);
[[nodiscard]] bool native_cpu_pass(void* machine);

/* The firmware has one state structure, so it serves one machine at a time.
 * Returns whether the new machine is the only one. */
[[nodiscard]] bool native_cpu_attach(void);
void native_cpu_detach(void);

#ifdef __cplusplus
}
#endif
