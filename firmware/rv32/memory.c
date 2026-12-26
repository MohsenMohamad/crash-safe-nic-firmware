/* The functions that GCC may call even in freestanding code. They work byte by
 * byte, because the firmware copies little and never in a hurry. Only memset works
 * in words: a control command clears its execution twice, and byte by byte this takes
 * a third of the time that a pass has (LOP-04). */

#include <stdint.h>
#include <string.h>

/* memset gets objects of any type. Without the attribute, C does not allow it to
 * write them as words. */
typedef uint32_t __attribute__((may_alias)) any_word;

void* memcpy(void* destination, const void* source, size_t size) {
    uint8_t* to = destination;
    const uint8_t* from = source;
    for (size_t i = 0; i < size; i++) {
        to[i] = from[i];
    }
    return destination;
}

void* memmove(void* destination, const void* source, size_t size) {
    uint8_t* to = destination;
    const uint8_t* from = source;
    if ((uintptr_t)to <= (uintptr_t)from) {
        return memcpy(destination, source, size);
    }
    /* The destination lies behind: a copy from the front would overwrite bytes
     * that are still to be read. */
    for (size_t left = size; left > 0U; left--) {
        to[left - 1U] = from[left - 1U];
    }
    return destination;
}

void* memset(void* destination, int value, size_t size) {
    uint8_t* to = destination;
    const uint32_t word = 0x01010101U * (uint8_t)value;
    size_t done = 0;
    /* The CPU has no misaligned access, so words begin at a multiple of 4. */
    while ((done < size) && (((uintptr_t)&to[done] % sizeof word) != 0U)) {
        to[done] = (uint8_t)value;
        done++;
    }
    void* const aligned = &to[done];
    any_word* const words = aligned;
    const size_t count = (size - done) / sizeof word;
    for (size_t i = 0; i < count; i++) {
        words[i] = word;
    }
    for (size_t i = done + (count * sizeof word); i < size; i++) {
        to[i] = (uint8_t)value;
    }
    return destination;
}

int memcmp(const void* left, const void* right, size_t size) {
    const uint8_t* a = left;
    const uint8_t* b = right;
    for (size_t i = 0; i < size; i++) {
        if (a[i] != b[i]) {
            return (a[i] < b[i]) ? -1 : 1;
        }
    }
    return 0;
}
