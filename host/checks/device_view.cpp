#include "host/checks/device_view.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>

#include "host/checks/spec.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/settings.h"
#include "interface/testbench.hpp"

namespace nic::checks {
namespace {

constexpr std::uint32_t kRegisterBytes = 0x500;
constexpr std::uint32_t kWord = 4;

constexpr std::uint32_t capabilities(const spec::Numbers& numbers, std::uint32_t version) {
    return numbers.pairs | (version << 8U) | (numbers.unicast << 16U) | (numbers.multicast << 24U);
}

/// HW_CAPS as it is read.
std::uint32_t shown_capabilities(const spec::Numbers& numbers, const PowerOn& options) {
    return options.hw_caps.value_or(
        capabilities(numbers, options.interface_version.value_or(spec::kInterfaceVersion)));
}

reference::Limits shown_limits(std::uint32_t capabilities) {
    return {.pairs = capabilities & 0xFFU,
            .unicast = (capabilities >> 16U) & 0xFFU,
            .multicast = capabilities >> 24U};
}

/// The room of the address map.
constexpr reference::Limits kRoom{.pairs = 4, .unicast = 16, .multicast = 32};

/// The sizes of the banks. A card that shows more than there is room for is refused at
/// its start, and nothing behind the listed words is read.
reference::Limits bank_limits(std::uint32_t capabilities) {
    const reference::Limits limits = shown_limits(capabilities);
    return {.pairs = std::min(limits.pairs, kRoom.pairs),
            .unicast = std::min(limits.unicast, kRoom.unicast),
            .multicast = std::min(limits.multicast, kRoom.multicast)};
}

/// Step 1 of the start sequence.
bool matches(const PowerOn& options, std::uint32_t capabilities) {
    const reference::Limits limits = shown_limits(capabilities);
    return options.hw_id.value_or(spec::kHwId) == spec::kHwId &&
           ((capabilities >> 8U) & 0xFFU) == spec::kInterfaceVersion && limits.pairs >= 1 &&
           limits.pairs <= kRoom.pairs && limits.unicast <= kRoom.unicast &&
           limits.multicast <= kRoom.multicast;
}

// TBL_CTL
constexpr std::uint32_t kBegin = 1;
constexpr std::uint32_t kCommit = 2;
constexpr std::uint32_t kDefaults = 3;

// ERR_STICKY
constexpr std::uint32_t kCommandMisuse = 1U << 0U;
constexpr std::uint32_t kTransactionMisuse = 1U << 1U;
constexpr std::uint32_t kResetMisuse = 1U << 2U;
constexpr std::uint32_t kCompletionMisuse = 1U << 3U;

bool in_settings(std::uint32_t address) {
    return address >= SETTINGS_BASE && address - SETTINGS_BASE < 0x1000;
}

}  // namespace

DeviceView::DeviceView(Profile profile, const PowerOn& options, std::uint32_t stage,
                       std::uint32_t part)
    : numbers_{spec::numbers(profile)},
      first_time_us_{options.time_us},
      limits_{bank_limits(shown_capabilities(numbers_, options))},
      stage_{stage},
      part_{part},
      identity_matches_{matches(options, shown_capabilities(numbers_, options))},
      registers_(kRegisterBytes / kWord),
      retained_(RETAINED_SIZE / kWord, Cell{.followed = true, .value = {}}),
      settings_{numbers_} {
    set(REG_HW_ID, options.hw_id.value_or(spec::kHwId));
    set(REG_HW_CAPS, shown_capabilities(numbers_, options));
    set(REG_LINK_STATE, 1);
    set(REG_LINK_RATE, numbers_.link_rate_kbit);
    for (const std::uint32_t offset :
         {REG_START_CAUSE, REG_BOOT_COUNT, REG_TIMER_CMP, REG_TIMER_ON, REG_FW_STATE,
          REG_ERR_STICKY, REG_HOST_STATE, REG_FEAT_OFFER_LOW, REG_FEAT_OFFER_HIGH,
          REG_FEAT_DRIVER_LOW, REG_FEAT_DRIVER_HIGH, REG_HOST_STATUS, REG_CC_STATE, REG_MB_STATE}) {
        set(offset, 0);
    }
    set(REG_CC_SEQ, options.cc_seq);
    set(REG_TBL_GEN, options.tbl_gen);
    set(REG_TBL_OLDEST, options.tbl_gen);
    for (std::uint32_t queue = 0; queue < numbers_.queues(); ++queue) {
        set(REG_QUEUE_BASE + (queue * REG_QUEUE_STRIDE) + REG_Q_STATE, 0);
        set(REG_QUEUE_BASE + (queue * REG_QUEUE_STRIDE) + REG_Q_HOST, 0);
        if (part >= 1) {
            set(REG_QUEUE_BASE + (queue * REG_QUEUE_STRIDE) + REG_Q_ERR, 0);
            set(REG_QUEUE_BASE + (queue * REG_QUEUE_STRIDE) + REG_Q_RATE, 0);
            set(REG_QUEUE_BASE + (queue * REG_QUEUE_STRIDE) + REG_Q_BURST, spec::kStartBurst);
        }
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
    if (stage_ >= 2 && in_settings(address)) {
        return settings_.window(address - SETTINGS_BASE);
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
            if (stage_ >= 2 && in_settings(entry.address)) {
                settings_.learn(entry.address - SETTINGS_BASE, entry.value);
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
        case Observed::classify_begin:
            held_[entry.address] = entry.value;
            break;
        case Observed::classify_end:
            // From part 1 on a frame that has a queue holds it until its chain has ended.
            if (part_ == 0 || entry.value >= DROP_BASE) {
                held_.erase(entry.address);
            }
            break;
        case Observed::frame_end:
            held_.erase(entry.address);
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
    settings_.discard();
}

void DeviceView::write(const Observation& entry) {
    if (const std::uint32_t misuse = misuse_of(entry); misuse != 0) {
        set(REG_ERR_STICKY, now(REG_ERR_STICKY) | misuse);
    } else if (stage_ >= 2 && in_settings(entry.address)) {
        settings_.write(entry.address - SETTINGS_BASE, entry.value);
    } else if (entry.address >= REGISTER_BASE && entry.address - REGISTER_BASE < kRegisterBytes) {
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
            set(offset, value);
            break;
        case REG_HOST_STATUS:
            set(offset, value & 1U);
            break;
        case REG_WDOG_FEED:
            watchdog_due_ns_ = entry.time_ns + spec::kWatchdogNs;
            break;
        // These change levels as an effect of the write, so only a read tells.
        case REG_CC_DONE:
        case REG_TBL_CTL:
            write_stage_2(offset, entry);
            break;
        case REG_MB_DONE:
            set(REG_MB_STATE, std::nullopt);
            break;
        case REG_RESET_DONE:
            set(REG_HOST_STATE, part_ >= 1 ? std::optional{0U} : std::nullopt);
            break;
        default:
            if (part_ >= 1) {
                write_queue(entry);
            }
            break;
    }
}

void DeviceView::write_stage_2(std::uint32_t offset, const Observation& entry) {
    if (offset == REG_CC_DONE) {
        set(REG_CC_STATE, stage_ >= 2 ? std::optional{0U} : std::nullopt);
        return;
    }
    if (stage_ < 2) {
        set(REG_TBL_GEN, std::nullopt);
        set(REG_TBL_OLDEST, std::nullopt);
        return;
    }
    switch (entry.value) {
        case kBegin:
            settings_.begin();
            break;
        case kCommit:
            settings_.commit();
            set(REG_TBL_GEN, generation() + 1);
            set(REG_TBL_OLDEST, oldest_held());
            break;
        case kDefaults:
            settings_.defaults();
            break;
        default:
            break;
    }
}

void DeviceView::write_queue(const Observation& entry) {
    const auto written = spec::queue_register(entry.address, numbers_.queues());
    if (!written) {
        return;
    }
    const std::uint32_t base = REG_QUEUE_BASE + (written->queue * REG_QUEUE_STRIDE);
    if (written->offset == REG_Q_RATE || written->offset == REG_Q_BURST) {
        set(base + written->offset, entry.value);
    }
    const auto taken = accepted(entry);
    if (!taken) {
        return;
    }
    if (empties_slot(entry)) {
        set(REG_CC_STATE, 0);
    }
    if (taken->runs()) {
        set(base + REG_Q_ERR, 0);
    }
    /// By command, from START on.
    constexpr std::array<std::uint32_t, 6> kNext = {spec::kRun, spec::kStopping, spec::kAborting,
                                                    spec::kRun, spec::kDisabled, spec::kHalted};
    set(base + REG_Q_STATE, kNext.at(taken->command - 1));
}

void DeviceView::halt(std::uint32_t queue) {
    set(REG_QUEUE_BASE + (queue * REG_QUEUE_STRIDE) + REG_Q_STATE, spec::kHalted);
}

bool DeviceView::legal(const QueueCommand& given) const {
    const std::uint32_t state = queue_state(given.queue);
    const bool may_run = host_enabled(given.queue) && driver_ok();
    if (given.command != spec::kStartQueue && part_ < 2) {
        return false;
    }
    switch (given.command) {
        case spec::kStartQueue:
            return state == spec::kDisabled && may_run;
        case spec::kStopQueue:
            return state == spec::kRun || state == spec::kError;
        case spec::kAbortQueue:
            return state == spec::kRun || state == spec::kStopping || state == spec::kError;
        case spec::kResumeQueue:
            return state == spec::kHalted && may_run;
        case spec::kReleaseQueue:
            return state == spec::kHalted;
        case spec::kForceQueue:
            return state == spec::kAborting;
        default:
            return false;
    }
}

std::optional<DeviceView::QueueCommand> DeviceView::accepted(const Observation& entry) const {
    const auto written = spec::queue_register(entry.address, numbers_.queues());
    if (part_ == 0 || entry.kind != Observed::write || !written || written->offset != REG_Q_CMD) {
        return std::nullopt;
    }
    const QueueCommand given{.queue = written->queue, .command = entry.value};
    return legal(given) ? std::optional{given} : std::nullopt;
}

bool DeviceView::empties_slot(const Observation& entry) const {
    const auto taken = accepted(entry);
    return taken && taken->command == spec::kAbortQueue && taken->queue == numbers_.queues() - 1 &&
           slot_is_full();
}

bool DeviceView::completes_reset(const Observation& entry) const {
    if (part_ == 0 || entry.kind != Observed::write || entry.address != spec::reg(REG_RESET_DONE) ||
        entry.value != 1 || !reset_requested()) {
        return false;
    }
    for (std::uint32_t queue = 0; queue < numbers_.queues(); ++queue) {
        if (queue_state(queue) != spec::kDisabled) {
            return false;
        }
    }
    return true;
}

std::uint32_t DeviceView::now(std::uint32_t offset) const {
    const auto& value = registers_[offset / kWord].value;
    return value ? *value : 0;
}

std::uint64_t DeviceView::features() const {
    return (std::uint64_t{now(REG_FEAT_DRIVER_HIGH)} << 32U) | now(REG_FEAT_DRIVER_LOW);
}

std::uint32_t DeviceView::oldest_held(std::uint32_t generation) const {
    std::uint32_t age = 0;
    for (const auto& [frame, held] : held_) {
        age = std::max(age, generation - held);
    }
    return generation - age;
}

bool DeviceView::completes_command(const Observation& entry) const {
    return stage_ >= 2 && entry.kind == Observed::write &&
           entry.address == spec::reg(REG_CC_DONE) && slot_is_full() &&
           (entry.value & 0xFFFFU) == (now(REG_CC_SEQ) & 0xFFFFU);
}

std::uint32_t DeviceView::misuse_of(const Observation& entry) const {
    if (stage_ < 2 || entry.kind != Observed::write) {
        return 0;
    }
    if (entry.address == spec::reg(REG_CC_DONE)) {
        return completes_command(entry) ? 0 : kCompletionMisuse;
    }
    if (part_ >= 1 && entry.address == spec::reg(REG_RESET_DONE)) {
        return completes_reset(entry) ? 0 : kResetMisuse;
    }
    if (const auto written = spec::queue_register(entry.address, numbers_.queues());
        part_ >= 1 && written && written->offset == REG_Q_CMD) {
        return accepted(entry) ? 0 : kCommandMisuse;
    }
    bool refused = in_settings(entry.address) && settings_.listed(entry.address - SETTINGS_BASE) &&
                   !settings_.open();
    if (entry.address == spec::reg(REG_TBL_CTL)) {
        refused = entry.value == kBegin
                      ? settings_.open() || !table_is_idle()
                      : (entry.value == kCommit || entry.value == kDefaults) && !settings_.open();
    }
    return refused ? kTransactionMisuse : 0;
}

bool DeviceView::commits(const Observation& entry) const {
    return stage_ >= 2 && entry.kind == Observed::write &&
           entry.address == spec::reg(REG_TBL_CTL) && entry.value == kCommit && settings_.open();
}

std::uint32_t DeviceView::events_caused_by(const Observation& entry) const {
    if (stage_ < 2 || entry.kind != Observed::write) {
        return 0;
    }
    if (completes_command(entry) || empties_slot(entry)) {
        return spec::bit(EVENT_CTRL);
    }
    if (completes_reset(entry)) {
        return spec::bit(EVENT_HOST);
    }
    if (commits(entry)) {
        const std::uint32_t next = generation() + 1;
        return (oldest_held(next) == next) == table_is_idle() ? 0 : spec::bit(EVENT_TABLE);
    }
    const std::uint32_t misuse = now(REG_ERR_STICKY);
    const bool cleared = entry.address == spec::reg(REG_ERR_STICKY) && (misuse & entry.value) != 0;
    const bool added = (misuse_of(entry) & ~misuse) != 0;
    return cleared || added ? spec::bit(EVENT_FATAL) : 0;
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
