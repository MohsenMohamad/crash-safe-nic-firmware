#include "host/random/tests/stand_in_memory.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

#include "host/checks/spec.hpp"
#include "host/random/tests/stand_in_reconciler.hpp"
#include "interface/firmware_port.h"

namespace nic::random {

std::vector<firmware_word> varying_words() {
    namespace spec = checks::spec;
    using Memory = FirmwareMemory;
    std::vector<firmware_word> words;
    const auto add = [&](std::size_t offset, firmware_word_kind kind, std::uint32_t period) {
        words.push_back(
            {.offset = static_cast<std::uint32_t>(offset), .kind = kind, .period = period});
    };
    add(offsetof(Memory, time_us), FIRMWARE_WORD_AGE, spec::kSweepAgeLimitUs);
    add(offsetof(Memory, next_sweep_us), FIRMWARE_WORD_DUE, 0);
    add(offsetof(Memory, last_sweep_us), FIRMWARE_WORD_AGE, spec::kSweepAgeLimitUs);
    add(offsetof(Memory, records), FIRMWARE_WORD_CYCLE, 1);
    add(offsetof(Memory, number), FIRMWARE_WORD_NUMBER, 0);
    add(offsetof(Memory, waiting_number), FIRMWARE_WORD_NUMBER, 0);
    const std::size_t first = offsetof(Memory, reconciler) + offsetof(ReconcilerMemory, queues);
    for (std::size_t queue = 0; queue < ReconcilerMemory{}.queues.size(); ++queue) {
        add(first + (queue * sizeof(ReconcilerMemory::Queue)) +
                offsetof(ReconcilerMemory::Queue, due_us),
            FIRMWARE_WORD_DUE, 0);
    }
    return words;
}

}  // namespace nic::random
