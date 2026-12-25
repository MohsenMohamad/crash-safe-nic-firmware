#include "firmware/tests/scripted_device.hpp"

#include <cstring>
#include <format>
#include <ostream>
#include <stdexcept>
#include <utility>

#include "firmware/tests/seam.h"
#include "interface/firmware_port.h"

namespace {

constexpr std::uint32_t all_events = 0xFF;
constexpr int pass_limit = 1000;

bool clears_on_one(std::uint32_t address) {
    return address == address_of(REG_EV_PENDING) || address == address_of(REG_QUEUE_PENDING) ||
           address == address_of(REG_ERR_STICKY);
}

}  // namespace

bool scripted_read(void* device, uint32_t address, uint32_t* value) {
    Access access{.kind = 'R', .address = address};
    const bool goes_on = static_cast<ScriptedDevice*>(device)->access(access);
    *value = access.value;
    return goes_on;
}

bool scripted_write(void* device, uint32_t address, uint32_t value) {
    Access access{.kind = 'W', .address = address, .value = value};
    return static_cast<ScriptedDevice*>(device)->access(access);
}

void PrintTo(const Access& access, std::ostream* out) {
    *out << std::format("{} {:#010x} {:#x}", access.kind, access.address, access.value);
}

ScriptedDevice::ScriptedDevice(std::uint32_t capabilities) {
    reg(REG_HW_ID) = 0x4E494331;
    reg(REG_HW_CAPS) = capabilities;
    reg(REG_LINK_STATE) = 1;
    reg(REG_LINK_RATE) = 10'000'000;
    // Whatever the retained RAM holds after a power loss.
    retained(0x0FF8) = 0xDEADBEEF;
    retained(0x0FFC) = 0x12345678;
}

void ScriptedDevice::raise_queue(std::uint32_t queue) {
    reg(REG_QUEUE_PENDING) |= 1U << queue;
    raise(EVENT_QUEUE);
}

bool ScriptedDevice::start(std::uint8_t pattern) {
    const std::uint32_t queues = (2 * (reg(REG_HW_CAPS) & 0xFFU)) + 1;
    reg(REG_TIMER_ON) = 0;
    reg(REG_FW_STATE) = 0;
    reg(REG_EV_PENDING) = all_events & ~(1U << EVENT_TIMER);
    reg(REG_QUEUE_PENDING) = (1U << queues) - 1;
    const firmware_memory memory = firmware_state();
    std::memset(memory.data, pattern, memory.size);
    return seam_start(this);
}

std::optional<bool> ScriptedDevice::pass() {
    bool ran_handler = false;
    if (!seam_pass(this, &ran_handler)) {
        return std::nullopt;
    }
    return ran_handler;
}

int ScriptedDevice::settle() {
    for (int ran = 0; ran < pass_limit; ran++) {
        const std::optional<bool> ran_handler = pass();
        if (!ran_handler) {
            throw std::runtime_error("the CPU stopped");
        }
        if (!*ran_handler) {
            return ran;
        }
    }
    throw std::runtime_error("the firmware does not become idle");
}

std::vector<Access> ScriptedDevice::take_accesses() { return std::exchange(accesses_, {}); }

bool ScriptedDevice::access(Access& access) {
    std::uint32_t& word = words_[access.address];
    if (access.kind == 'R') {
        access.value = word;
    } else if (clears_on_one(access.address)) {
        word &= ~access.value;
        if (reg(REG_QUEUE_PENDING) == 0) {
            reg(REG_EV_PENDING) &= ~(1U << EVENT_QUEUE);
        }
    } else {
        word = access.value;
    }
    accesses_.push_back(access);
    // A copy, because the hook may replace itself.
    if (const Hook hook = hook_) {
        hook(access);
    }
    if (left_ && --*left_ == 0) {
        left_.reset();
        return false;
    }
    return true;
}

Access reads(std::uint32_t offset, std::uint32_t value) {
    return {.kind = 'R', .address = address_of(offset), .value = value};
}

Access writes(std::uint32_t offset, std::uint32_t value) {
    return {.kind = 'W', .address = address_of(offset), .value = value};
}

Access reads_queue(std::uint32_t queue, std::uint32_t offset, std::uint32_t value) {
    return reads(REG_QUEUE_BASE + (queue * REG_QUEUE_STRIDE) + offset, value);
}

Access reads_retained(std::uint32_t offset, std::uint32_t value) {
    return {.kind = 'R', .address = RETAINED_BASE + offset, .value = value};
}

Access writes_retained(std::uint32_t offset, std::uint32_t value) {
    return {.kind = 'W', .address = RETAINED_BASE + offset, .value = value};
}

std::string state_bytes() {
    const firmware_memory memory = firmware_state();
    std::string bytes(memory.size, '\0');
    std::memcpy(bytes.data(), memory.data, memory.size);
    return bytes;
}
