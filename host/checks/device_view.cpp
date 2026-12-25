#include "host/checks/device_view.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>

#include "host/checks/spec.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"

namespace nic::checks {
namespace {

constexpr std::uint32_t kRegisterBytes = 0x500;
constexpr std::uint32_t kWord = 4;

constexpr std::uint32_t capabilities(const spec::Numbers& numbers, std::uint32_t version) {
    return numbers.pairs | (version << 8U) | (numbers.unicast << 16U) | (numbers.multicast << 24U);
}

bool matches(const PowerOn& options) {
    return options.hw_id.value_or(spec::kHwId) == spec::kHwId &&
           options.interface_version.value_or(spec::kInterfaceVersion) == spec::kInterfaceVersion;
}

}  // namespace

DeviceView::DeviceView(Profile profile, const PowerOn& options)
    : numbers_{spec::numbers(profile)},
      first_time_us_{options.time_us},
      identity_matches_{matches(options)},
      registers_(kRegisterBytes / kWord),
      retained_(RETAINED_SIZE / kWord, Cell{.followed = true, .value = {}}) {
    set(REG_HW_ID, options.hw_id.value_or(spec::kHwId));
    set(REG_HW_CAPS,
        capabilities(numbers_, options.interface_version.value_or(spec::kInterfaceVersion)));
    set(REG_LINK_STATE, 1);
    set(REG_LINK_RATE, numbers_.link_rate_kbit);
    for (const std::uint32_t offset :
         {REG_START_CAUSE, REG_BOOT_COUNT, REG_TIMER_CMP, REG_TIMER_ON, REG_FW_STATE,
          REG_ERR_STICKY, REG_HOST_STATE, REG_FEAT_OFFER_LOW, REG_FEAT_OFFER_HIGH,
          REG_FEAT_DRIVER_LOW, REG_FEAT_DRIVER_HIGH, REG_HOST_STATUS, REG_CC_STATE, REG_CC_SEQ,
          REG_MB_STATE, REG_TBL_GEN, REG_TBL_OLDEST}) {
        set(offset, 0);
    }
    for (std::uint32_t queue = 0; queue < numbers_.queues(); ++queue) {
        set(REG_QUEUE_BASE + (queue * REG_QUEUE_STRIDE) + REG_Q_STATE, 0);
        set(REG_QUEUE_BASE + (queue * REG_QUEUE_STRIDE) + REG_Q_HOST, 0);
    }
}

const DeviceView::Cell* DeviceView::cell(std::uint32_t address) const {
    if (address >= REGISTER_BASE && address - REGISTER_BASE < kRegisterBytes) {
        return &registers_[(address - REGISTER_BASE) / kWord];
    }
    if (address >= RETAINED_BASE && address - RETAINED_BASE < RETAINED_SIZE) {
        return &retained_[(address - RETAINED_BASE) / kWord];
    }
    return nullptr;
}

DeviceView::Cell* DeviceView::cell(std::uint32_t address) {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast): the object is not const here
    return const_cast<Cell*>(std::as_const(*this).cell(address));
}

void DeviceView::set(std::uint32_t offset, std::optional<std::uint32_t> value) {
    registers_[offset / kWord] = {.followed = true, .value = value};
}

std::uint32_t DeviceView::events() const {
    return events_ | (queues_ != 0 ? spec::bit(EVENT_QUEUE) : 0);
}

std::uint32_t DeviceView::time_us(std::uint64_t time_ns) const {
    return first_time_us_ + static_cast<std::uint32_t>(time_ns / spec::kNsPerUs);
}

std::optional<std::uint32_t> DeviceView::value(std::uint32_t address, std::uint64_t time_ns) const {
    switch (address) {
        case spec::reg(REG_TIME_US):
            return time_us(time_ns);
        case spec::reg(REG_TIME_S):
            return static_cast<std::uint32_t>(time_ns / spec::kNsPerSecond);
        case spec::reg(REG_EV_PENDING):
            return events();
        case spec::reg(REG_QUEUE_PENDING):
            return queues_;
        default:
            break;
    }
    const Cell* found = cell(address);
    return found == nullptr ? std::nullopt : found->value;
}

void DeviceView::apply(const Observation& entry) {
    switch (entry.kind) {
        case Observed::cpu_start:
            start(entry);
            break;
        case Observed::read:
            if (Cell* read = cell(entry.address); read != nullptr && read->followed) {
                read->value = entry.value;
            }
            break;
        case Observed::write:
            write(entry);
            break;
        case Observed::level:
            if (entry.address == spec::reg(REG_TIMER_ON)) {
                timer_due_ns_.reset();
            }
            if (Cell* changed = cell(entry.address); changed != nullptr && changed->followed) {
                changed->value = entry.value;
            }
            break;
        case Observed::pending:
            if (entry.address == spec::reg(REG_QUEUE_PENDING)) {
                queues_ |= entry.value & numbers_.queue_mask();
            } else {
                events_ |= entry.value & spec::kClearableEvents;
            }
            break;
        default:
            break;
    }
}

void DeviceView::start(const Observation& entry) {
    set(REG_START_CAUSE, entry.value);
    set(REG_BOOT_COUNT, ++boot_count_);
    set(REG_TIMER_ON, 0);
    set(REG_FW_STATE, 0);
    timer_due_ns_.reset();
    events_ = spec::kEventsAfterStart & spec::kClearableEvents;
    queues_ = numbers_.queue_mask();
    watchdog_due_ns_ = entry.time_ns + spec::kWatchdogNs;
}

void DeviceView::write(const Observation& entry) {
    if (entry.address >= REGISTER_BASE && entry.address - REGISTER_BASE < kRegisterBytes) {
        write_register(entry.address - REGISTER_BASE, entry);
    } else if (Cell* written = cell(entry.address); written != nullptr) {
        written->value = entry.value;
    }
}

void DeviceView::write_register(std::uint32_t offset, const Observation& entry) {
    const std::uint32_t value = entry.value;
    switch (offset) {
        case REG_EV_PENDING:
            events_ &= ~value;
            break;
        case REG_QUEUE_PENDING:
            queues_ &= ~value;
            break;
        case REG_ERR_STICKY:
            if (const auto now = registers_[offset / kWord].value; now) {
                set(offset, *now & ~value);
            }
            break;
        case REG_TIMER_CMP:
            timer_compare_ = value;
            set(offset, value);
            if (timer_armed()) {
                arm(entry.time_ns);
            }
            break;
        case REG_TIMER_ON:
            set(offset, value & 1U);
            timer_due_ns_.reset();
            if ((value & 1U) != 0) {
                arm(entry.time_ns);
            }
            break;
        case REG_FW_STATE:
            // A write of an unlisted value is ignored.
            if (value <= spec::kFailed) {
                set(offset, value);
            }
            break;
        case REG_FEAT_OFFER_LOW:
        case REG_FEAT_OFFER_HIGH:
        case REG_HOST_STATUS:
            set(offset, value);
            break;
        case REG_WDOG_FEED:
            watchdog_due_ns_ = entry.time_ns + spec::kWatchdogNs;
            break;
        // These change levels as an effect of the write, so only a read tells.
        case REG_CC_DONE:
            set(REG_CC_STATE, std::nullopt);
            break;
        case REG_MB_DONE:
            set(REG_MB_STATE, std::nullopt);
            break;
        case REG_RESET_DONE:
            set(REG_HOST_STATE, std::nullopt);
            break;
        case REG_TBL_CTL:
            set(REG_TBL_GEN, std::nullopt);
            set(REG_TBL_OLDEST, std::nullopt);
            break;
        default:
            break;
    }
}

void DeviceView::arm(std::uint64_t time_ns) {
    const std::uint32_t now = time_us(time_ns);
    if (spec::reached(now, timer_compare_)) {
        timer_due_ns_ = time_ns;
    } else {
        const std::uint32_t remaining = timer_compare_ - now;
        timer_due_ns_ = ((time_ns / spec::kNsPerUs) + remaining) * spec::kNsPerUs;
    }
}

}  // namespace nic::checks
