#include "firmware/tests/scripted_device.hpp"

#include <algorithm>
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

// The offset of a register within its queue, or nothing.
std::optional<std::uint32_t> queue_offset(std::uint32_t address) {
    constexpr std::uint32_t begin = address_of(REG_QUEUE_BASE);
    if (address < begin || address >= begin + (9 * REG_QUEUE_STRIDE)) {
        return std::nullopt;
    }
    return (address - begin) % REG_QUEUE_STRIDE;
}

// "Reset" in docs/spec/host-interface.md. The words without a meaning become 0 too.
Bank defaults_of(const Bank& bank) {
    Bank defaults = bank;
    for (auto& [offset, word] : defaults) {
        if (offset != SET_MAC_LOW && offset != SET_MAC_HIGH) {
            word = offset == SET_PAIRS ? 1 : 0;
        }
    }
    return defaults;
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
    const auto fill = [this](std::uint32_t begin, std::uint32_t size) {
        for (std::uint32_t offset = begin; offset < begin + size; offset += 4) {
            active_[offset] = 0xC0DE0000 | offset;
        }
    };
    const std::uint32_t pairs = capabilities & 0xFFU;
    fill(SET_RX_MODE, SET_RSS_KEY + 40);
    fill(SET_COALESCING, 2 * pairs * SET_COALESCING_STRIDE);
    fill(SET_RSS_TABLE, 128);
    fill(SET_VLAN, 4096 / 8);
    fill(SET_UNICAST, (capabilities >> 16U & 0xFFU) * SET_FILTER_STRIDE);
    fill(SET_MULTICAST, (capabilities >> 24U) * SET_FILTER_STRIDE);
    // Whatever the retained RAM holds after a power loss.
    retained(0x0FF8) = 0xDEADBEEF;
    retained(0x0FFC) = 0x12345678;
}

void ScriptedDevice::raise_queue(std::uint32_t queue) {
    reg(REG_QUEUE_PENDING) |= 1U << queue;
    raise(EVENT_QUEUE);
}

void ScriptedDevice::negotiate(std::uint64_t features) {
    reg(REG_FEAT_DRIVER_LOW) = static_cast<std::uint32_t>(features);
    reg(REG_FEAT_DRIVER_HIGH) = static_cast<std::uint32_t>(features >> 32U);
}

void ScriptedDevice::enable_queue(std::uint32_t queue, bool enabled) {
    queue_reg(queue, REG_Q_HOST) = enabled ? 1 : 0;
    raise_queue(queue);
}

void ScriptedDevice::set_driver_ok() {
    reg(REG_HOST_STATE) |= 2U;
    raise(EVENT_HOST);
}

void ScriptedDevice::request_reset() {
    reg(REG_HOST_STATE) = 1;
    raise(EVENT_HOST);
}

void ScriptedDevice::set_queue_state(std::uint32_t queue, std::uint32_t state) {
    queue_reg(queue, REG_Q_STATE) = state;
    raise_queue(queue);
}

void ScriptedDevice::misuse(std::uint32_t bit) {
    reg(REG_ERR_STICKY) |= 1U << bit;
    raise(EVENT_FATAL);
}

void ScriptedDevice::finish_dma(std::uint32_t queue) {
    queue_reg(queue, REG_Q_INFLIGHT) = 0;
    const std::uint32_t state = queue_reg(queue, REG_Q_STATE);
    if (state == 2 || state == 3) {
        set_queue_state(queue, 4);
    }
}

// STOP and ABORT. Without a chain in flight the queue is HALTED at once.
void ScriptedDevice::leave(std::uint32_t queue, std::uint32_t state) {
    set_queue_state(queue, queue_reg(queue, REG_Q_INFLIGHT) == 0 ? 4 : state);
}

// QUE-07, for ABORT and FORCE of the control queue.
void ScriptedDevice::empty_slot() {
    if (reg(REG_CC_STATE) != 0) {
        reg(REG_CC_STATE) = 0;
        raise(EVENT_CTRL);
    }
}

// The table of commands in docs/spec/device-interface.md, and QUE-02.
void ScriptedDevice::command_queue(const Access& access) {
    const std::uint32_t queue = (access.address - address_of(REG_QUEUE_BASE)) / REG_QUEUE_STRIDE;
    const std::uint32_t state = queue_reg(queue, REG_Q_STATE);
    const bool may_run = queue_reg(queue, REG_Q_HOST) == 1 && (reg(REG_HOST_STATE) & 2U) != 0;
    const bool is_control = queue + 1 == queues();
    if (access.value == 0 || access.value > 6) {
        faults_.push_back(access);
    } else if ((access.value == 1 && state == 0 && may_run) ||
               (access.value == 4 && state == 4 && may_run)) {
        queue_reg(queue, REG_Q_ERR) = 0;
        set_queue_state(queue, 1);
    } else if (access.value == 2 && (state == 1 || state == 5)) {
        leave(queue, 2);
    } else if (access.value == 3 && (state == 1 || state == 2 || state == 5)) {
        leave(queue, 3);
        if (is_control) {
            empty_slot();
        }
    } else if (access.value == 5 && state == 4) {
        set_queue_state(queue, 0);
    } else if (access.value == 6 && state == 3) {
        queue_reg(queue, REG_Q_INFLIGHT) = 0;
        set_queue_state(queue, 4);
        if (is_control) {
            empty_slot();
        }
    } else {
        misuse(0);
    }
}

// QUE-05.
void ScriptedDevice::finish_reset(std::uint32_t value) {
    bool is_legal = value == 1 && (reg(REG_HOST_STATE) & 1U) != 0;
    for (std::uint32_t queue = 0; queue < queues(); queue++) {
        is_legal = is_legal && queue_reg(queue, REG_Q_STATE) == 0;
    }
    if (!is_legal) {
        misuse(2);
        return;
    }
    resets_++;
    reg(REG_HOST_STATE) &= ~1U;
    raise(EVENT_HOST);
}

void ScriptedDevice::post(std::span<const std::uint8_t> command, bool truncated) {
    std::ranges::fill(window_, std::uint8_t{0xEE});
    std::ranges::copy(command, window_.begin());
    const auto length = static_cast<std::uint32_t>(command.size());
    reg(REG_CC_STATE) = length << 16U | (truncated ? 3U : 1U);
    reg(REG_CC_SEQ)++;
    raise(EVENT_CTRL);
}

void ScriptedDevice::release() {
    held_ = false;
    reg(REG_TBL_OLDEST) = reg(REG_TBL_GEN);
    raise(EVENT_TABLE);
}

void ScriptedDevice::access_settings(Access& access) {
    Bank& shown = shadow_ ? *shadow_ : active_;
    const auto word = shown.find(access.address - SETTINGS_BASE);
    if (word == shown.end()) {
        faults_.push_back(access);
    } else if (access.kind == 'R') {
        access.value = word->second;
    } else if (shadow_) {
        word->second = access.value;
    } else {
        misuse(1);
    }
}

void ScriptedDevice::access_command(Access& access) {
    const std::uint32_t offset = access.address - COMMAND_BASE;
    if (access.kind == 'W' || offset % 4 != 0) {
        faults_.push_back(access);
        return;
    }
    for (std::uint32_t byte = 0; byte < 4; byte++) {
        access.value |= std::uint32_t{window_.at(offset + byte)} << (8 * byte);
    }
}

void ScriptedDevice::control_table(std::uint32_t value) {
    if (value == 1 && !shadow_ && reg(REG_TBL_OLDEST) == reg(REG_TBL_GEN)) {
        shadow_ = active_;
    } else if (value == 2 && shadow_) {
        active_ = *shadow_;
        shadow_.reset();
        reg(REG_TBL_GEN)++;
        if (held_) {
            raise(EVENT_TABLE);
        } else {
            reg(REG_TBL_OLDEST) = reg(REG_TBL_GEN);
        }
    } else if (value == 3 && shadow_) {
        shadow_ = defaults_of(*shadow_);
    } else {
        misuse(1);
    }
}

void ScriptedDevice::complete(std::uint32_t value) {
    const bool is_full = (reg(REG_CC_STATE) & 1U) != 0;
    if (!is_full || (value & 0xFFFFU) != (reg(REG_CC_SEQ) & 0xFFFFU)) {
        misuse(3);
        return;
    }
    statuses_.push_back(value >> 16U);
    reg(REG_CC_STATE) = 0;
    raise(EVENT_CTRL);
}

bool ScriptedDevice::start(std::uint8_t pattern) {
    reg(REG_TIMER_ON) = 0;
    reg(REG_FW_STATE) = 0;
    shadow_.reset();
    reg(REG_EV_PENDING) = all_events & ~(1U << EVENT_TIMER);
    reg(REG_QUEUE_PENDING) = (1U << queues()) - 1;
    const firmware_memory memory = firmware_state();
    std::memset(memory.data, pattern, memory.size);
    return seam_start(this);
}

std::optional<bool> ScriptedDevice::pass() {
    if (pass_hook_) {
        pass_hook_();
    }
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

bool ScriptedDevice::run_until(std::uint32_t end) {
    constexpr std::uint32_t longest_pass = 100;
    std::uint32_t& now = reg(REG_TIME_US);
    while (static_cast<std::int32_t>(end - now) > 0) {
        const auto wait = static_cast<std::int32_t>(reg(REG_TIMER_CMP) - now);
        if (reg(REG_TIMER_ON) != 0 && wait <= 0) {
            reg(REG_TIMER_ON) = 0;
            raise(EVENT_TIMER);
        }
        const std::optional<bool> ran_handler = pass();
        if (!ran_handler) {
            return false;
        }
        if (*ran_handler) {
            now += longest_pass;
        } else {
            // Only the timer can end the wait.
            const bool is_first = static_cast<std::int32_t>(end - reg(REG_TIMER_CMP)) > 0;
            now = reg(REG_TIMER_ON) != 0 && is_first ? reg(REG_TIMER_CMP) : end;
        }
    }
    return true;
}

std::vector<Access> ScriptedDevice::take_accesses() { return std::exchange(accesses_, {}); }

bool ScriptedDevice::access(Access& access) {
    std::uint32_t& word = words_[access.address];
    if (access.address >= SETTINGS_BASE && access.address < SETTINGS_BASE + 0x1000) {
        access_settings(access);
    } else if (access.address >= COMMAND_BASE && access.address < COMMAND_BASE + COMMAND_SIZE) {
        access_command(access);
    } else if (access == writes(REG_TBL_CTL, access.value)) {
        control_table(access.value);
    } else if (access == writes(REG_CC_DONE, access.value)) {
        complete(access.value);
    } else if (access == writes(REG_RESET_DONE, access.value)) {
        finish_reset(access.value);
    } else if (access.kind == 'W' && queue_offset(access.address) == REG_Q_CMD) {
        command_queue(access);
    } else if (access.kind == 'R') {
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

Access writes_queue(std::uint32_t queue, std::uint32_t offset, std::uint32_t value) {
    return writes(REG_QUEUE_BASE + (queue * REG_QUEUE_STRIDE) + offset, value);
}

Access writes_settings(std::uint32_t offset, std::uint32_t value) {
    return {.kind = 'W', .address = SETTINGS_BASE + offset, .value = value};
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
