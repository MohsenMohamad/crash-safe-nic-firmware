#include <stdint.h>
#include <string.h>

#include "interface/registers.h"

/* Forms that the rules must allow: a typed enumeration, attributes, a copied array,
 * a clamped shift, a loop with a pointer check, an early return and a bit test. */

enum phase : uint8_t { PHASE_IDLE, PHASE_BUSY, PHASE_LAST };

enum : uint32_t { SLOTS = 4, READY_BITS = 0x30 };

struct slot {
    uint32_t sequence;
    enum phase phase;
    bool used;
    uint8_t bytes[4];
};

struct table {
    struct slot slots[SLOTS];
    uint32_t next;
};

uint32_t read32(uint32_t address);
void write32(uint32_t address, uint32_t value);
[[nodiscard]] bool table_add(struct table* table, const uint8_t* bytes, uint32_t length);
uint32_t table_scan(struct table* table);

static uint32_t queue_register(uint32_t queue, uint32_t offset) {
    return REGISTER_BASE + REG_QUEUE_BASE + (queue * REG_QUEUE_STRIDE) + offset;
}

static struct slot* find_free(struct table* table) {
    for (uint32_t i = 0; i < SLOTS; ++i) {
        if (!table->slots[i].used) {
            return &table->slots[i];
        }
    }
    return NULL;
}

bool table_add(struct table* table, const uint8_t* bytes, uint32_t length) {
    struct slot* slot = find_free(table);
    if ((slot == NULL) || (length > sizeof(slot->bytes))) {
        return false;
    }
    *slot = (struct slot){.sequence = table->next, .phase = PHASE_IDLE, .used = true};
    (void)memcpy(slot->bytes, bytes, length);
    table->next += 1U;
    return true;
}

uint32_t table_scan(struct table* table) {
    uint32_t events = read32(REGISTER_BASE + REG_EV_PENDING) & ~(1U << EVENT_QUEUE);
    if ((events & (1U << EVENT_FATAL)) != 0U) {
        write32(REGISTER_BASE + REG_EV_PENDING, 1U << EVENT_FATAL);
    }
    for (uint32_t i = 0; i < SLOTS; ++i) {
        struct slot* slot = &table->slots[i];
        switch (slot->phase) {
            case PHASE_IDLE:
                slot->phase = PHASE_BUSY;
                [[fallthrough]];
            case PHASE_BUSY:
                events |= READY_BITS & read32(queue_register(i, REG_Q_STATE));
                break;
            case PHASE_LAST:
            default:
                break;
        }
        slot->bytes[0] = (uint8_t)(events >> 8U);
    }
    const uint32_t queue = read32(REGISTER_BASE + REG_QUEUE_PENDING) & (1U << (events & 7U));
    return (queue != 0U) ? events : table->next;
}
