#include "firmware/dev.h"

#include "firmware/hal.h"
#include "firmware/queue.h"
#include "interface/registers.h"

enum : uint32_t {
    MODEL_IDENTITY = 0x4E494331, /* HW_ID */
    INTERFACE_VERSION = 1,       /* HW_CAPS bits 15:8 */
    LINK_UP = 1U << 0U,          /* LINK_STATE, and `status` of the configuration space */
};

/* The offered features of docs/spec/host-interface.md. */
enum : uint32_t {
    FEATURES_LOW = (1U << 5U)      /* MAC */
                   | (1U << 16U)   /* STATUS */
                   | (1U << 17U)   /* CTRL_VQ */
                   | (1U << 18U)   /* CTRL_RX */
                   | (1U << 19U)   /* CTRL_VLAN */
                   | (1U << 22U)   /* MQ */
                   | (1U << 23U),  /* CTRL_MAC_ADDR */
    FEATURES_HIGH = (1U << 0U)     /* 32 VERSION_1 */
                    | (1U << 21U)  /* 53 NOTF_COAL */
                    | (1U << 28U), /* 60 RSS */
};

bool dev_check_hardware(struct settings_sizes* sizes) {
    const uint32_t identity = hal_read(REG_HW_ID);
    const uint32_t capabilities = hal_read(REG_HW_CAPS);
    const uint32_t pairs = capabilities & 0xFFU;
    const uint32_t version = (capabilities >> 8U) & 0xFFU;
    const uint32_t unicast = (capabilities >> 16U) & 0xFFU;
    const uint32_t multicast = capabilities >> 24U;
    if ((identity != MODEL_IDENTITY) || (version != INTERFACE_VERSION)) {
        return false;
    }
    /* The address map has no room for more, and offsets are computed from these. */
    if ((pairs == 0U) || (pairs > QUEUE_MAX_PAIRS) || (unicast > SETTINGS_MAX_UNICAST) ||
        (multicast > SETTINGS_MAX_MULTICAST)) {
        return false;
    }
    sizes->pairs = pairs;
    sizes->unicast = unicast;
    sizes->multicast = multicast;
    return true;
}

void dev_offer_features(void) {
    hal_write(REG_FEAT_OFFER_LOW, FEATURES_LOW);
    hal_write(REG_FEAT_OFFER_HIGH, FEATURES_HIGH);
}

void dev_serve_host(struct dev_state* dev) { dev->host = hal_read(REG_HOST_STATE); }

void dev_serve_link(struct dev_state* dev) {
    dev->link = hal_read(REG_LINK_STATE);
    dev->link_rate = hal_read(REG_LINK_RATE);
    /* The device notifies the host only of a changed value, so the write needs no
     * condition. */
    hal_write(REG_HOST_STATUS, dev->link & LINK_UP);
}

uint32_t dev_changed_events(const struct dev_state* dev) {
    const uint32_t host = hal_read(REG_HOST_STATE);
    const uint32_t link = hal_read(REG_LINK_STATE);
    const uint32_t link_rate = hal_read(REG_LINK_RATE);
    uint32_t changed = 0;
    if (host != dev->host) {
        changed |= 1U << EVENT_HOST;
    }
    if ((link != dev->link) || (link_rate != dev->link_rate)) {
        changed |= 1U << EVENT_LINK;
    }
    return changed;
}
