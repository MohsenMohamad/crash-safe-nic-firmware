#include "model/tests/stand_in.h"

#include <stddef.h>
#include <stdint.h>

#include "interface/firmware_port.h"

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the firmware
// functions have no arguments that could carry these.
static struct stand_in_script start_script;
static struct stand_in_script pass_script;
static struct stand_in_view seen;
static uint8_t state[64];
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

void stand_in_play(struct stand_in_script start, struct stand_in_script pass) {
    start_script = start;
    pass_script = pass;
    seen = (struct stand_in_view){0};
}

struct stand_in_view stand_in_seen(void) { return seen; }

/* A frame of its own, so that a restart skips more than one. */
static void perform(const struct stand_in_step* step) {
    if (step->write) {
        device_write32(step->address, step->value);
    } else {
        seen.last_read = device_read32(step->address);
    }
}

static void play(struct stand_in_script script) {
    for (size_t i = 0; i < script.count; ++i) {
        perform(&script.steps[i]);
    }
}

void firmware_start(void) {
    seen.first_byte = state[0];
    seen.last_byte = state[sizeof state - 1];
    ++seen.starts;
    for (size_t i = 0; i < sizeof state; ++i) {
        state[i] = 0;
    }
    play(start_script);
}

bool firmware_pass(void) {
    play(pass_script);
    return pass_script.handled;
}

struct firmware_memory firmware_state(void) {
    return (struct firmware_memory){.data = state, .size = sizeof state};
}
