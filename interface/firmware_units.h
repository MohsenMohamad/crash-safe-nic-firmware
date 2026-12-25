#pragma once

/* The firmware functions that have tests of their own. They use their arguments
 * only: no state and no device access. */

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Module `pending`, LOP-01 and LOP-02: the event that a pass serves.
 *   pending   the pending events, one bit each, not 0
 *   run       number of this handler run since the CPU start. The first is 1
 *   rotated   the event of the last rotating pass, EVENT_LINK if there was none */
[[nodiscard]] uint32_t pending_select(uint32_t pending, uint32_t run, uint32_t rotated);

/* Module `hal`: whether a time in µs is reached, by the comparison of DEV-01. */
[[nodiscard]] bool hal_time_reached(uint32_t now, uint32_t deadline);

#ifdef __cplusplus
}
#endif
