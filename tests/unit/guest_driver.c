#include "guest_driver.h"

#include <linux/virtio_config.h>
#include <linux/virtio_net.h>
#include <linux/virtio_ring.h>

#define BIT(number) (UINT64_C(1) << (number))

const uint64_t linux_features = BIT(VIRTIO_NET_F_MAC) | BIT(VIRTIO_NET_F_STATUS) |
                                BIT(VIRTIO_NET_F_CTRL_VQ) | BIT(VIRTIO_NET_F_CTRL_RX) |
                                BIT(VIRTIO_NET_F_CTRL_VLAN) | BIT(VIRTIO_NET_F_MQ) |
                                BIT(VIRTIO_NET_F_CTRL_MAC_ADDR) | BIT(VIRTIO_F_VERSION_1) |
                                BIT(VIRTIO_NET_F_NOTF_COAL) | BIT(VIRTIO_NET_F_RSS);
const uint64_t linux_needed_features =
    BIT(VIRTIO_F_VERSION_1) | BIT(VIRTIO_NET_F_CTRL_VQ) | BIT(VIRTIO_NET_F_MQ);

const uint16_t linux_next = VRING_DESC_F_NEXT;
const uint16_t linux_write = VRING_DESC_F_WRITE;
const uint16_t linux_indirect = VRING_DESC_F_INDIRECT;
const uint16_t linux_no_interrupt = VRING_AVAIL_F_NO_INTERRUPT;

const size_t linux_net_header_size = sizeof(struct virtio_net_hdr_mrg_rxbuf);
const size_t linux_num_buffers_offset = offsetof(struct virtio_net_hdr_mrg_rxbuf, num_buffers);

/* Any alignment that the used ring accepts will do. */
enum { ALIGNMENT = 64 };

static struct vring ring_at(void* memory, unsigned size) {
    struct vring ring;
    vring_init(&ring, size, memory, ALIGNMENT);
    return ring;
}

size_t ring_available_offset(void* memory, unsigned size) {
    return (size_t)((char*)ring_at(memory, size).avail - (char*)memory);
}

size_t ring_used_offset(void* memory, unsigned size) {
    return (size_t)((char*)ring_at(memory, size).used - (char*)memory);
}

size_t ring_size(unsigned size) { return vring_size(size, ALIGNMENT); }

void ring_describe(void* memory, unsigned size, unsigned index, uint64_t address, uint32_t length,
                   uint16_t flags, uint16_t next) {
    ring_at(memory, size).desc[index] =
        (struct vring_desc){.addr = address, .len = length, .flags = flags, .next = next};
}

void ring_publish(void* memory, unsigned size, uint16_t head) {
    struct vring ring = ring_at(memory, size);
    ring.avail->ring[ring.avail->idx % size] = head;
    ring.avail->idx++;
}

void ring_set_available_index(void* memory, unsigned size, uint16_t index) {
    ring_at(memory, size).avail->idx = index;
}

void ring_set_available_flags(void* memory, unsigned size, uint16_t flags) {
    ring_at(memory, size).avail->flags = flags;
}

uint16_t ring_used_flags(void* memory, unsigned size) { return ring_at(memory, size).used->flags; }

uint16_t ring_used_index(void* memory, unsigned size) { return ring_at(memory, size).used->idx; }

uint32_t ring_used_head(void* memory, unsigned size, unsigned slot) {
    return ring_at(memory, size).used->ring[slot].id;
}

uint32_t ring_used_length(void* memory, unsigned size, unsigned slot) {
    return ring_at(memory, size).used->ring[slot].len;
}
