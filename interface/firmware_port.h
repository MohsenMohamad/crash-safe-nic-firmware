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

/* Words of the state structure that take new values forever, although the firmware does
 * not behave in a new way. An exhaustive exploration compares states byte by byte and
 * would never end without this list. Every such word is in it. A word that is not in the
 * list counts with its value. `period` is in µs for the first two kinds. */
// NOLINTNEXTLINE(cppcoreguidelines-use-enum-class, performance-enum-size): C has no enum class.
enum firmware_word_kind : uint32_t {
    FIRMWARE_WORD_DUE,    /* A time. Something is due `period` after it, by DEV-01. */
    FIRMWARE_WORD_AGE,    /* A time. Its age is compared with `period`, and nothing is due. */
    FIRMWARE_WORD_CYCLE,  /* Only the remainder modulo `period` matters. With 1 nothing does. */
    FIRMWARE_WORD_NUMBER, /* A copy of CC_SEQ that is only compared with it. `period` is 0. */
};
struct firmware_word {
    uint32_t offset; /* From the start of the state structure, a multiple of 4. */
    enum firmware_word_kind kind;
    uint32_t period;
};
struct firmware_words {
    const struct firmware_word* words;
    size_t count;
};
struct firmware_words firmware_varying_words(void);

#ifdef __cplusplus
}
#endif
