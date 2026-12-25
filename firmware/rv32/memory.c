/* The functions that GCC may call even in freestanding code. They work byte by
 * byte, because the firmware copies little and never in a hurry. */

#include <stdint.h>
#include <string.h>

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
    for (size_t i = 0; i < size; i++) {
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
