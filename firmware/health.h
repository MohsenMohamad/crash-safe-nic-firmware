#pragma once

/* Detection of faults. */

#include <stdint.h>

#include "firmware/pending.h"

/* Clears the reported interface misuse and asks for an early sweep. */
void health_serve_fatal(struct pending_state* pending);

/* Reads the level of FATAL. Returns its event bit if the level is not 0, which is
 * what the sweep expects, otherwise 0. */
[[nodiscard]] uint32_t health_changed_events(void);
