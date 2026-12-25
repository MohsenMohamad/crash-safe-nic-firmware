#pragma once

/* The part of the C library that the firmware may use. memory.c defines it. */

#include <stddef.h>

void* memcpy(void* destination, const void* source, size_t size);
void* memmove(void* destination, const void* source, size_t size);
void* memset(void* destination, int value, size_t size);
[[nodiscard]] int memcmp(const void* left, const void* right, size_t size);
