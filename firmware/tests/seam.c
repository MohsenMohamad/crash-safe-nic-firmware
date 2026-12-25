#include "firmware/tests/seam.h"

#include <setjmp.h>

#include "interface/firmware_port.h"

struct run {
    jmp_buf stop;
    void* device;
};

/* The access functions have no argument that could carry this. */
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables)
static struct run current;

uint32_t device_read32(uint32_t address) {
    uint32_t value = 0;
    if (!scripted_read(current.device, address, &value)) {
        longjmp(current.stop, 1);
    }
    return value;
}

void device_write32(uint32_t address, uint32_t value) {
    if (!scripted_write(current.device, address, value)) {
        longjmp(current.stop, 1);
    }
}

bool seam_start(void* device) {
    current.device = device;
    if (setjmp(current.stop) != 0) {
        return false;
    }
    firmware_start();
    return true;
}

bool seam_pass(void* device, bool* ran_handler) {
    current.device = device;
    if (setjmp(current.stop) != 0) {
        return false;
    }
    *ran_handler = firmware_pass();
    return true;
}
