#pragma once

/* Every device access (FWK-02). Each function makes exactly one. The other
 * modules name a register by its offset in interface/registers.h. */

#include <stdint.h>

#include "interface/firmware_units.h"

[[nodiscard]] uint32_t hal_read(uint32_t offset);
void hal_write(uint32_t offset, uint32_t value);

/* The same for a word of the retained RAM. */
[[nodiscard]] uint32_t hal_read_retained(uint32_t offset);
void hal_write_retained(uint32_t offset, uint32_t value);

/* The same for a word of the settings window, by its offset in interface/settings.h. */
[[nodiscard]] uint32_t hal_read_settings(uint32_t offset);
void hal_write_settings(uint32_t offset, uint32_t value);

/* The same for a word of the control command window, which is read-only. */
[[nodiscard]] uint32_t hal_read_command(uint32_t offset);
