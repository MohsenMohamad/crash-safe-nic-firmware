#include "model/native_cpu.h"

#include <setjmp.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

#include "interface/firmware_port.h"

/* The access functions have no argument that could carry the first two. They are
 * valid only while the firmware runs, so nothing here has to be saved between
 * passes. */
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): see above
static struct {
    jmp_buf restart_point;
    void* running_machine;
    unsigned int attached_machines;
} native;
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

bool native_cpu_attach(void) {
    ++native.attached_machines;
    return native.attached_machines == 1;
}

void native_cpu_detach(void) { --native.attached_machines; }

void native_cpu_start(void* machine) {
    native.running_machine = machine;
    if (setjmp(native.restart_point) == 0) {
        firmware_start();
    }
    native.running_machine = NULL;
}

bool native_cpu_pass(void* machine) {
    native.running_machine = machine;
    if (setjmp(native.restart_point) != 0) {
        native.running_machine = NULL;
        return false;
    }
    const bool handled = firmware_pass();
    native.running_machine = NULL;
    return handled;
}

static uint32_t access_device(uint32_t address, uint32_t value, bool write) {
    if (native.running_machine == NULL) {
        /* No device and no record to note it in. */
        abort();
    }
    const struct native_answer answer =
        native_machine_access(native.running_machine, address, value, write);
    if (answer.cpu_restarted) {
        longjmp(native.restart_point, 1);
    }
    return answer.value;
}

uint32_t device_read32(uint32_t address) { return access_device(address, 0, false); }

void device_write32(uint32_t address, uint32_t value) { (void)access_device(address, value, true); }
