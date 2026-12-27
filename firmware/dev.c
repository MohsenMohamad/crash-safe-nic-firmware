#include "firmware/dev.h"

#include "firmware/ctrl.h"
#include "firmware/hal.h"
#include "interface/registers.h"

enum : uint32_t {
    MODEL_IDENTITY = 0x4E494331, /* HW_ID */
    INTERFACE_VERSION = 1,       /* HW_CAPS bits 15:8 */
    LINK_UP = 1U << 0U,          /* LINK_STATE, and `status` of the configuration space */
};

/* HOST_STATE. */
enum : uint32_t {
    RESET_REQUESTED = 1U << 0U,
    DRIVER_OK = 1U << 1U,
};

/* HIF-03: a driver without one of these gets no queue. */
enum : uint32_t {
    REQUIRED_LOW = (1U << 17U)    /* CTRL_VQ */
                   | (1U << 22U), /* MQ */
    REQUIRED_HIGH = 1U << 0U,     /* 32 VERSION_1 */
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

uint32_t dev_read_host(void) { return hal_read(REG_HOST_STATE); }

uint32_t dev_serve_host(struct dev_state* dev) {
    dev->host = dev_read_host();
    return dev->host;
}

bool dev_is_reset_requested(uint32_t host) { return (host & RESET_REQUESTED) != 0U; }

/* FEAT_DRIVER is read after HOST_STATE. In the other order, a DRIVER_OK that rises
 * between the reads would come with the features of the driver before it. */
struct queue_permit dev_read_permit(uint32_t host) {
    struct queue_permit permit = {0};
    if ((host & (RESET_REQUESTED | DRIVER_OK)) != DRIVER_OK) {
        return permit;
    }
    const uint32_t low = hal_read(REG_FEAT_DRIVER_LOW);
    const uint32_t high = hal_read(REG_FEAT_DRIVER_HIGH);
    if (((low & REQUIRED_LOW) != REQUIRED_LOW) || ((high & REQUIRED_HIGH) != REQUIRED_HIGH)) {
        return permit;
    }
    permit.may_run = 1;
    permit.link_rate = hal_read(REG_LINK_RATE);
    return permit;
}

/* The numbers are the steps of docs/spec/firmware.md, "Host reset". If the CPU stops
 * after COMMIT, RESET_REQ is still set, and the defaults are committed again (HRS-02). */
uint32_t dev_continue_reset(struct dev_state* dev, const struct queue_state* queues,
                            uint32_t settled, struct trace_state* trace, uint32_t now) {
    dev->reset_waits = 0;
    /* 1. Not finished: the event of the queue continues the reset. */
    if (!queue_are_all_disabled(queues)) {
        return settled;
    }
    uint32_t last_settled = settled;
    /* 2. An unsettled bank would refuse BEGIN (TBL-03). */
    if ((last_settled != 0U) && (dev->defaults_committed == 0U)) {
        settings_begin();
        settings_fill_defaults();
        settings_commit();
        dev->defaults_committed = 1;
        last_settled = ctrl_read_settled();
    }
    if (last_settled == 0U) {
        dev->reset_waits = 1;
        return last_settled;
    }
    /* 3 */
    hal_write(REG_RESET_DONE, 1);
    trace_record(trace, now, TRACE_RESET, 0);
    dev->defaults_committed = 0; /* The next request needs its own. */
    return last_settled;
}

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
