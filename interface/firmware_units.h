#pragma once

/* The firmware functions that have checks of their own. They use their arguments
 * only: no state, and no device access except where it says so. */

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

/* The control commands. No loop in the three functions and in what they call runs
 * more than 312 times. */

/* Module `ctrl`, step 3 of the execution: the status byte, 0 or 1.
 *   command    class, command, data. The first min(length, 312) bytes
 *   length     bytes in the window, 2 to 4,096. 4,096 if truncated
 *   truncated  CC_STATE.TRUNCATED: the command is longer than the window
 *   features   FEAT_DRIVER, the low word in the low half
 *   pairs      P of HW_CAPS, 1 to 4
 * Not for a MAC_TABLE_SET of 313 to 4,096 bytes that is not truncated, because its
 * second count can lie behind the copy. ctrl_mac_table_fits decides there. */
[[nodiscard]] uint32_t ctrl_validate(const uint8_t* command, uint32_t length, bool truncated,
                                     uint64_t features, uint32_t pairs);

/* Module `ctrl`, MAC_TABLE_SET: whether `data_length` is 8 + 6 * (unicast + multicast)
 * without a wrap. The counts are any two values. `data_length` leaves out class and
 * command and is at most 4,094. */
[[nodiscard]] bool ctrl_mac_table_fits(uint32_t unicast, uint32_t multicast, uint32_t data_length);

/* Module `settings`, the edit of step 4 for every command except MAC_TABLE_SET. The
 * command is valid and not truncated, and a transaction is open. `command`, `length`
 * and `pairs` are those of ctrl_validate. Reads and writes the settings window through
 * `hal`, and accesses nothing else. BEGIN and COMMIT are not part of it. */
void settings_edit(const uint8_t* command, uint32_t length, uint32_t pairs);

#ifdef __cplusplus
}
#endif
