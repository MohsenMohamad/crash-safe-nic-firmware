#pragma once

/* The device as a whole: hardware check, feature offer, host state and link. */

#include <stdint.h>

#include "firmware/settings.h"

/* What the last service of HOST and of LINK read. */
struct dev_state {
    uint32_t host;      /* HOST_STATE */
    uint32_t link;      /* LINK_STATE */
    uint32_t link_rate; /* LINK_RATE */
};

/* Start step 1. Returns whether this firmware can run on this hardware, and only
 * then sets the sizes. Accesses are reads only. */
[[nodiscard]] bool dev_check_hardware(struct settings_sizes* sizes);

/* Start step 3, HIF-01. */
void dev_offer_features(void);

void dev_serve_host(struct dev_state* dev);

/* LNK-01: shows the link state to the host. */
void dev_serve_link(struct dev_state* dev);

/* Reads the levels of HOST and LINK. Returns the bits of the events whose level
 * differs from the last service. */
[[nodiscard]] uint32_t dev_changed_events(const struct dev_state* dev);
