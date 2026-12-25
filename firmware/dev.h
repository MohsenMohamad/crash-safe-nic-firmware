#pragma once

/* The device as a whole: hardware check, feature offer, host state and link. */

#include <stdint.h>

/* What the last service of HOST and of LINK read. */
struct dev_state {
    uint32_t host;      /* HOST_STATE */
    uint32_t link;      /* LINK_STATE */
    uint32_t link_rate; /* LINK_RATE */
};

/* Start step 1. Returns the number of virtqueues, or 0 if this firmware cannot
 * run on this hardware. Writes nothing. */
[[nodiscard]] uint32_t dev_check_hardware(void);

/* Start step 3, HIF-01. */
void dev_offer_features(void);

void dev_serve_host(struct dev_state* dev);

/* LNK-01: shows the link state to the host. */
void dev_serve_link(struct dev_state* dev);

/* Reads the levels of HOST and LINK. Returns the bits of the events whose level
 * differs from the last service. */
[[nodiscard]] uint32_t dev_changed_events(const struct dev_state* dev);
