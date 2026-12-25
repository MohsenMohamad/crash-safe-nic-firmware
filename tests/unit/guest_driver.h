#pragma once

/* The driver side of a split ring, built with the Linux headers. It is C, because
 * those headers do not compile as C++. The tests take every virtio number from
 * here, so the device is compared with Linux and not with itself. */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The features of HIF-01, and the ones without which HIF-03 refuses service. */
extern const uint64_t linux_features;
extern const uint64_t linux_needed_features;

extern const uint16_t linux_next;
extern const uint16_t linux_write;
extern const uint16_t linux_indirect;
extern const uint16_t linux_no_interrupt;

extern const size_t linux_net_header_size;
extern const size_t linux_num_buffers_offset;

/* Offsets of the parts of a ring that starts at `memory`. */
size_t ring_available_offset(void* memory, unsigned size);
size_t ring_used_offset(void* memory, unsigned size);
size_t ring_size(unsigned size);

void ring_describe(void* memory, unsigned size, unsigned index, uint64_t address, uint32_t length,
                   uint16_t flags, uint16_t next);
/* Puts a chain into the next slot and moves the available index. */
void ring_publish(void* memory, unsigned size, uint16_t head);
void ring_set_available_index(void* memory, unsigned size, uint16_t index);
void ring_set_available_flags(void* memory, unsigned size, uint16_t flags);

uint16_t ring_used_flags(void* memory, unsigned size);
uint16_t ring_used_index(void* memory, unsigned size);
uint32_t ring_used_head(void* memory, unsigned size, unsigned slot);
uint32_t ring_used_length(void* memory, unsigned size, unsigned slot);

#ifdef __cplusplus
}
#endif
