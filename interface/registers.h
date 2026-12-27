#pragma once

/* Where things are in docs/spec/device-interface.md: register offsets and event
 * numbers. Values such as HW_ID, keys, command codes and magics are left out.
 * Firmware, device model and tests each take them from the specification, so
 * that a wrong one shows. An offset gets its place here when a stage needs it. */

#include <stdint.h>

// NOLINTBEGIN(cppcoreguidelines-use-enum-class, performance-enum-size)
// C has no enum class, and every address and offset has the type of an access.

enum : uint32_t {
    REGISTER_BASE = 0x40000000,
    RETAINED_BASE = 0x40030000,
    RETAINED_SIZE = 0x2000,
};

/* Offsets from REGISTER_BASE. */
enum : uint32_t {
    REG_HW_ID = 0x000,
    REG_HW_CAPS = 0x004,
    REG_START_CAUSE = 0x008,
    REG_BOOT_COUNT = 0x00C,
    REG_SW_RESTART = 0x010,
    REG_TIME_US = 0x014,
    REG_TIME_S = 0x018,
    REG_TIMER_CMP = 0x01C,
    REG_TIMER_ON = 0x020,
    REG_WDOG_FEED = 0x024,
    REG_FW_STATE = 0x028,
    REG_PANIC = 0x02C,
    REG_EV_PENDING = 0x040,
    REG_QUEUE_PENDING = 0x044,
    REG_ERR_STICKY = 0x048,
    REG_HOST_STATE = 0x060,
    REG_RESET_DONE = 0x064,
    REG_FEAT_OFFER_LOW = 0x068,
    REG_FEAT_OFFER_HIGH = 0x06C,
    REG_FEAT_DRIVER_LOW = 0x070,
    REG_FEAT_DRIVER_HIGH = 0x074,
    REG_LINK_STATE = 0x078,
    REG_LINK_RATE = 0x07C,
    REG_HOST_STATUS = 0x080,
    REG_CC_STATE = 0x0A0,
    REG_CC_SEQ = 0x0A4,
    REG_CC_DONE = 0x0A8,
    REG_MB_STATE = 0x0C0,
    REG_MB_DONE = 0x0C4,
    REG_EVT_HEAD = 0x0C8,
    REG_TBL_CTL = 0x100,
    REG_TBL_GEN = 0x104,
    REG_TBL_OLDEST = 0x108,
};

/* Counter k is at REG_COUNTER_BASE + 4 * k. The specification lists what each one counts. */
enum : uint32_t {
    REG_COUNTER_BASE = 0x500,
};

/* Virtqueue q starts at REG_QUEUE_BASE + q * REG_QUEUE_STRIDE. */
enum : uint32_t {
    REG_QUEUE_BASE = 0x200,
    REG_QUEUE_STRIDE = 0x40,
    REG_Q_STATE = 0x00,
    REG_Q_CMD = 0x04,
    REG_Q_HOST = 0x08,
    REG_Q_INFLIGHT = 0x0C,
    REG_Q_ERR = 0x10,
    REG_Q_RATE = 0x14,
    REG_Q_BURST = 0x18,
    REG_Q_BYTES = 0x1C,
    REG_Q_THROTTLED = 0x20,
    REG_Q_AGE_US = 0x24,
};

/* Bit numbers in EV_PENDING. The order is also the priority of the loop. */
enum : uint32_t {
    EVENT_FATAL = 0,
    EVENT_HOST = 1,
    EVENT_QUEUE = 2,
    EVENT_CTRL = 3,
    EVENT_TABLE = 4,
    EVENT_TIMER = 5,
    EVENT_MBOX = 6,
    EVENT_LINK = 7,
    EVENT_COUNT = 8,
};

// NOLINTEND(cppcoreguidelines-use-enum-class, performance-enum-size)
