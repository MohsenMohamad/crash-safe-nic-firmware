#pragma once

/* Stands in for the firmware behind interface/firmware_port.h. It plays a fixed
 * list of accesses and decides nothing by itself. */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct stand_in_step {
    uint32_t address;
    uint32_t value;
    bool write;
};

struct stand_in_script {
    const struct stand_in_step* steps;
    size_t count;
    bool handled; /* What firmware_pass returns. Unused in the start sequence. */
};

/* The same script runs again until another one is set. The caller keeps the steps. */
void stand_in_play(struct stand_in_script start, struct stand_in_script pass);

/* What the stand-in saw since stand_in_play. */
struct stand_in_view {
    uint8_t first_byte; /* Of the state structure, when the last start began. */
    uint8_t last_byte;
    uint32_t starts;
    uint32_t last_read;
};
struct stand_in_view stand_in_seen(void);

#ifdef __cplusplus
}
#endif
