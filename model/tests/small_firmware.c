/* Stands in for the firmware where a test needs queues that run. It offers every feature,
 * finishes a reset, starts every queue that it may, and answers every control command: ERR
 * above class 6, otherwise OK without doing anything. */

#include <stdint.h>

#include "interface/firmware_port.h"
#include "interface/registers.h"
#include "interface/settings.h"

enum : uint32_t {
    FEATURES_LOW = 0x00CF0020, /* HIF-01. */
    FEATURES_HIGH = 0x10200001,
    RESET_REQUESTED = 1,
    DRIVER_READY = 2,
    START = 1,
    RATE_KBIT = 10000000,
    PERIOD_US = 20000, /* For the watchdog. */
    LARGEST_CLASS = 6,
    ERR = 1U << 16U,
};

// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): the port wants a state.
static uint32_t state;

static uint32_t get(uint32_t offset) { return device_read32(REGISTER_BASE + offset); }
static void set(uint32_t offset, uint32_t value) { device_write32(REGISTER_BASE + offset, value); }

static void arm_timer(void) {
    set(REG_WDOG_FEED, 1);
    set(REG_TIMER_CMP, get(REG_TIME_US) + PERIOD_US);
    set(REG_TIMER_ON, 1);
}

void firmware_start(void) {
    state = 0;
    set(REG_FEAT_OFFER_LOW, FEATURES_LOW);
    set(REG_FEAT_OFFER_HIGH, FEATURES_HIGH);
    arm_timer();
    set(REG_FW_STATE, 1);
}

static void start_queues(void) {
    const uint32_t control = 2 * (get(REG_HW_CAPS) & 0xFFU);
    for (uint32_t queue = 0; queue <= control; ++queue) {
        const uint32_t base = REG_QUEUE_BASE + (queue * REG_QUEUE_STRIDE);
        if (get(base + REG_Q_STATE) == 0 && get(base + REG_Q_HOST) == 1) {
            set(base + REG_Q_RATE, RATE_KBIT);
            set(base + REG_Q_CMD, START);
        }
    }
}

bool firmware_pass(void) {
    const uint32_t events = get(REG_EV_PENDING);
    if (events == 0) {
        return false;
    }
    set(REG_EV_PENDING, events);
    set(REG_QUEUE_PENDING, get(REG_QUEUE_PENDING));
    arm_timer();
    set(REG_HOST_STATUS, get(REG_LINK_STATE));
    if ((get(REG_HOST_STATE) & RESET_REQUESTED) != 0) {
        set(REG_RESET_DONE, 1);
    }
    if ((get(REG_HOST_STATE) & DRIVER_READY) != 0) {
        start_queues();
    }
    if ((get(REG_CC_STATE) & 1U) != 0) {
        const uint32_t class_of_command = device_read32(COMMAND_BASE) & 0xFFU;
        set(REG_CC_DONE,
            (get(REG_CC_SEQ) & 0xFFFFU) | (class_of_command > LARGEST_CLASS ? ERR : 0));
    }
    return true;
}

struct firmware_memory firmware_state(void) {
    return (struct firmware_memory){.data = &state, .size = sizeof state};
}
