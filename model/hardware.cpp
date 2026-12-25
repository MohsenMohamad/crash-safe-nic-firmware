#include "model/hardware.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <random>
#include <span>

#include "interface/registers.h"
#include "interface/settings.h"
#include "model/settings.hpp"

namespace nic {
namespace {

struct Parameters {
    Sizes sizes;
    std::uint32_t link_rate_kbit = 0;
};

constexpr Parameters kPrimary{.sizes = {.pairs = 4, .unicast_entries = 16, .multicast_entries = 32},
                              .link_rate_kbit = 10'000'000};
constexpr Parameters kSmall{.sizes = {.pairs = 2, .unicast_entries = 2, .multicast_entries = 2},
                            .link_rate_kbit = 1'000'000};

constexpr std::uint32_t kHwId = 0x4E494331;
constexpr std::uint8_t kInterfaceVersion = 1;
constexpr std::uint32_t kRestartKey = 0x52535430;

// START_CAUSE.
constexpr std::uint32_t kPowerOn = 0;
constexpr std::uint32_t kWatchdog = 1;
constexpr std::uint32_t kSoftware = 2;
constexpr std::uint32_t kPanic = 3;

constexpr std::uint32_t kFwStateFailed = 2;  // The last listed value.
constexpr std::uint32_t kLinkUp = 1;
constexpr std::uint32_t kResetReq = 1U << 0U;
constexpr std::uint32_t kDriverOk = 1U << 1U;
constexpr std::uint32_t kErrStickyBits = 0x1F;
constexpr std::uint32_t kSettingsMisuse = 1U << 1U;
constexpr std::uint32_t kCommandMisuse = 1U << 3U;
constexpr std::uint32_t kSlotFull = 1U << 0U;
constexpr std::uint32_t kCommandTruncated = 1U << 1U;
constexpr std::uint32_t kSlotBytesShift = 16;
constexpr std::uint32_t kQueueDisabled = 0;

// TBL_CTL.
constexpr std::uint32_t kBegin = 1;
constexpr std::uint32_t kCommit = 2;
constexpr std::uint32_t kDefaults = 3;

// Fills the command window where it has no defined value. It is not 0, so that a firmware
// which looks behind the command does not find harmless values there.
constexpr std::uint8_t kUndefinedByte = 0xEE;
constexpr std::size_t kSmallestCommand = 2;  // Class and command. RNG-16 stops anything shorter.
constexpr std::size_t kSmallestRequest = 20;
constexpr std::size_t kLargestRequest = 256;

constexpr std::uint32_t kRegisterBytes = 0x1000;
constexpr std::uint32_t kSettingsWindowBytes = 0x1000;
constexpr std::uint32_t kSequenceBits = 0xFFFF;  // Of CC_DONE.
constexpr std::uint64_t kAccessNs = 100;
constexpr std::uint64_t kNsPerUs = 1'000;
constexpr std::uint64_t kNsPerS = 1'000'000'000;
constexpr std::uint64_t kWatchdogNs = 100'000'000;

constexpr std::uint32_t bit(std::uint32_t number) { return std::uint32_t{1} << number; }

constexpr std::uint32_t queue_register(std::uint32_t queue, std::uint32_t offset) {
    return REG_QUEUE_BASE + (queue * REG_QUEUE_STRIDE) + offset;
}

constexpr std::uint32_t hw_caps(const Sizes& sizes, std::uint8_t version) {
    return sizes.pairs | (std::uint32_t{version} << 8U) | (sizes.unicast_entries << 16U) |
           (sizes.multicast_entries << 24U);
}

}  // namespace

Hardware::Hardware(Profile profile, const PowerOn& options, Observer& observer)
    : observer_{&observer} {
    const Parameters& parameters = profile == Profile::primary ? kPrimary : kSmall;
    fixed_ = {
        .hw_id = options.hw_id.value_or(kHwId),
        .hw_caps = options.hw_caps.value_or(
            hw_caps(parameters.sizes, options.interface_version.value_or(kInterfaceVersion))),
        .sizes = parameters.sizes,
        .queue_count = (2 * parameters.sizes.pairs) + 1,
        .first_time_us = options.time_us,
    };
    state_.link_rate = parameters.link_rate_kbit;
    // The standard fixes the output of this generator, so a seed means the same
    // contents with every compiler.
    std::mt19937_64 random{options.retained_seed};
    std::ranges::generate(state_.retained, [&] { return static_cast<std::uint32_t>(random()); });
    state_.command.fill(kUndefinedByte);
    state_.cc_seq = options.cc_seq;
    state_.banks.at(state_.active_bank) = factory_settings();
    state_.tbl_gen = options.tbl_gen;
    start_cpu(kPowerOn);
    if (options.hw_caps && options.interface_version) {
        fault();
    }
}

// --- Time and order

std::uint32_t Hardware::time_us() const {
    return fixed_.first_time_us + static_cast<std::uint32_t>(state_.now_ns / kNsPerUs);
}

/// The comparison of DEV-01: `(i32)(TIME_US - TIMER_CMP) ≥ 0`.
bool Hardware::timer_reached() const {
    return static_cast<std::int32_t>(time_us() - state_.timer_cmp) >= 0;
}

std::uint64_t Hardware::next_due_ns() const {
    if (!state_.timer_on) {
        return state_.watchdog_due_ns;
    }
    if (timer_reached()) {
        return state_.now_ns;
    }
    const std::uint32_t ticks = state_.timer_cmp - time_us();
    const std::uint64_t timer_due_ns = ((state_.now_ns / kNsPerUs) + ticks) * kNsPerUs;
    return std::min(timer_due_ns, state_.watchdog_due_ns);
}

void Hardware::advance_to(std::uint64_t time_ns) {
    for (std::uint64_t due = next_due_ns(); due < time_ns; due = next_due_ns()) {
        state_.now_ns = due;
        settle();
    }
    state_.now_ns = time_ns;
}

/// The timer comes before the watchdog. Both are timer expiries for BEH-01, and
/// the registers end up the same in either order.
void Hardware::settle() {
    fire_timer_if_reached();
    if (state_.watchdog_due_ns <= state_.now_ns) {
        start_cpu(kWatchdog);
    }
}

bool Hardware::access(Access& access, Scheduler& scheduler, Stimulus& stimulus) {
    const std::uint32_t boots = state_.boot_count;
    const auto restarted = [&] { return state_.boot_count != boots; };
    // The numbers are those of Scheduler.
    settle();  // 1
    if (restarted()) {
        return false;
    }
    scheduler.before(access, stimulus);  // 2
    if (restarted()) {
        return false;
    }
    take_effect(access);                    // 3
    scheduler.after(access, stimulus);      // 4
    advance_to(state_.now_ns + kAccessNs);  // 5
    return true;
}

// --- Registers

void Hardware::take_effect(Access& access) {
    if (access.write) {
        // Recorded first, because the effects of a write follow it.
        record(Observed::write, access.address, access.value);
        if (!store(access.address, access.value)) {
            fault(access.address);
        }
        return;
    }
    const std::optional<std::uint32_t> value = load(access.address);
    access.value = value.value_or(0);
    record(Observed::read, access.address, access.value);
    if (!value) {
        fault(access.address);
    }
}

std::optional<std::uint32_t> Hardware::load(std::uint32_t address) const {
    if (address % sizeof(std::uint32_t) != 0) {
        return std::nullopt;
    }
    if (address - REGISTER_BASE < kRegisterBytes) {
        return load_register(address - REGISTER_BASE);
    }
    if (address - SETTINGS_BASE < kSettingsWindowBytes) {
        return load_setting(address - SETTINGS_BASE);
    }
    if (address - COMMAND_BASE < COMMAND_SIZE) {
        return load_command(address - COMMAND_BASE);
    }
    if (address - RETAINED_BASE < RETAINED_SIZE) {
        return state_.retained.at((address - RETAINED_BASE) / sizeof(std::uint32_t));
    }
    return std::nullopt;
}

bool Hardware::store(std::uint32_t address, std::uint32_t value) {
    if (address % sizeof(std::uint32_t) != 0) {
        return false;
    }
    if (address - REGISTER_BASE < kRegisterBytes) {
        return store_register(address - REGISTER_BASE, value);
    }
    if (address - SETTINGS_BASE < kSettingsWindowBytes) {
        return store_setting(address - SETTINGS_BASE, value);
    }
    if (address - RETAINED_BASE < RETAINED_SIZE) {
        state_.retained.at((address - RETAINED_BASE) / sizeof(std::uint32_t)) = value;
        return true;
    }
    return false;
}

std::optional<std::uint32_t> Hardware::load_register(std::uint32_t offset) const {
    switch (offset) {
        case REG_HW_ID:
            return fixed_.hw_id;
        case REG_HW_CAPS:
            return fixed_.hw_caps;
        case REG_START_CAUSE:
            return state_.start_cause;
        case REG_BOOT_COUNT:
            return state_.boot_count;
        case REG_TIME_US:
            return time_us();
        case REG_TIME_S:
            return static_cast<std::uint32_t>(state_.now_ns / kNsPerS);
        case REG_TIMER_CMP:
            return state_.timer_cmp;
        case REG_TIMER_ON:
            return state_.timer_on ? 1 : 0;
        case REG_FW_STATE:
            return state_.fw_state;
        case REG_EV_PENDING:
            return ev_pending();
        case REG_QUEUE_PENDING:
            return state_.queue_events;
        case REG_ERR_STICKY:
            return state_.err_sticky;
        case REG_HOST_STATE:
            return state_.host_state;
        case REG_FEAT_OFFER_LOW:
            return state_.features_offered[0];
        case REG_FEAT_OFFER_HIGH:
            return state_.features_offered[1];
        case REG_FEAT_DRIVER_LOW:
            return state_.features_negotiated[0];
        case REG_FEAT_DRIVER_HIGH:
            return state_.features_negotiated[1];
        case REG_LINK_STATE:
            return state_.link_state;
        case REG_LINK_RATE:
            return state_.link_rate;
        case REG_HOST_STATUS:
            return state_.host_status;
        case REG_CC_STATE:
            return state_.cc_state;
        case REG_CC_SEQ:
            return state_.cc_seq;
        case REG_MB_STATE:
            return state_.mb_state;
        case REG_TBL_GEN:
            return state_.tbl_gen;
        case REG_TBL_OLDEST:
            return oldest_generation();
        default:
            return load_queue_register(offset);
    }
}

std::optional<std::uint32_t> Hardware::load_queue_register(std::uint32_t offset) const {
    const std::uint32_t queue = (offset - REG_QUEUE_BASE) / REG_QUEUE_STRIDE;
    if (offset < REG_QUEUE_BASE || queue >= fixed_.queue_count) {
        return std::nullopt;
    }
    switch ((offset - REG_QUEUE_BASE) % REG_QUEUE_STRIDE) {
        case REG_Q_STATE:
            return kQueueDisabled;  // Q_CMD does not exist before stage 3.
        case REG_Q_HOST:
            return (state_.queues_enabled >> queue) & 1U;
        default:
            return std::nullopt;
    }
}

bool Hardware::store_register(std::uint32_t offset, std::uint32_t value) {
    switch (offset) {
        case REG_SW_RESTART:
            if (value == kRestartKey) {
                start_cpu(kSoftware);
            }
            return true;
        case REG_TIMER_CMP:
            state_.timer_cmp = value;
            fire_timer_if_reached();
            return true;
        case REG_TIMER_ON:
            state_.timer_on = (value & 1U) != 0;
            fire_timer_if_reached();
            return true;
        case REG_WDOG_FEED:
            feed_watchdog();
            return true;
        case REG_FW_STATE:
            if (value <= kFwStateFailed) {
                state_.fw_state = value;
            }
            return true;
        case REG_PANIC:
            start_cpu(kPanic);
            return true;
        case REG_EV_PENDING:
            // `events` never holds the QUEUE bit, which is read-only here.
            state_.events &= ~value;
            return true;
        case REG_QUEUE_PENDING:
            state_.queue_events &= ~value;
            return true;
        case REG_ERR_STICKY:
            change_misuse(state_.err_sticky & ~value);
            return true;
        case REG_FEAT_OFFER_LOW:
            state_.features_offered[0] = value;
            return true;
        case REG_FEAT_OFFER_HIGH:
            state_.features_offered[1] = value;
            return true;
        case REG_HOST_STATUS:
            state_.host_status = value & kLinkUp;
            return true;
        case REG_CC_DONE:
            finish_command(value);
            return true;
        case REG_TBL_CTL:
            control_table(value);
            return true;
        default:
            return false;
    }
}

std::uint32_t Hardware::ev_pending() const {
    return state_.events | (state_.queue_events != 0 ? bit(EVENT_QUEUE) : 0);
}

std::uint32_t Hardware::all_queues() const { return bit(fixed_.queue_count) - 1; }

std::uint32_t Hardware::oldest_generation() const {
    return state_.old_generation_held ? state_.tbl_gen - 1 : state_.tbl_gen;
}

// --- Settings bank and command slot

/// The shadow while a transaction is open, otherwise the active bank.
std::optional<std::uint32_t> Hardware::load_setting(std::uint32_t offset) const {
    if (!stored_bits(offset, fixed_.sizes)) {
        return std::nullopt;
    }
    const std::uint32_t shown =
        state_.transaction_open ? 1 - state_.active_bank : state_.active_bank;
    return state_.banks.at(shown).word(offset);
}

bool Hardware::store_setting(std::uint32_t offset, std::uint32_t value) {
    const std::optional<std::uint32_t> bits = stored_bits(offset, fixed_.sizes);
    if (!bits) {
        return false;
    }
    if (state_.transaction_open) {
        shadow().word(offset) = value & *bits;
    } else {
        change_misuse(state_.err_sticky | kSettingsMisuse);
    }
    return true;
}

/// TBL_CTL. A refused command changes nothing but ERR_STICKY.
void Hardware::control_table(std::uint32_t command) {
    if (command < kBegin || command > kDefaults) {
        return;  // Unlisted values are ignored.
    }
    // TBL-03 keeps BEGIN away from a bank that packets still use.
    const bool allowed = command == kBegin
                             ? !state_.transaction_open && oldest_generation() == state_.tbl_gen
                             : state_.transaction_open;
    if (!allowed) {
        change_misuse(state_.err_sticky | kSettingsMisuse);
        return;
    }
    if (command == kBegin) {
        shadow() = state_.banks.at(state_.active_bank);
        state_.transaction_open = true;
    } else if (command == kCommit) {
        // TBL-01: one step for all fields.
        state_.active_bank = 1 - state_.active_bank;
        ++state_.tbl_gen;
        state_.transaction_open = false;
    } else {
        shadow() = reset_settings(shadow());
    }
}

std::uint32_t Hardware::load_command(std::uint32_t offset) const {
    std::uint32_t word = 0;
    for (std::uint32_t byte = 0; byte < sizeof word; ++byte) {
        word |= std::uint32_t{state_.command.at(offset + byte)} << (8 * byte);
    }
    return word;
}

/// CC_DONE. The record of the write shows the status byte to the host.
void Hardware::finish_command(std::uint32_t value) {
    if ((state_.cc_state & kSlotFull) == 0 ||
        (value & kSequenceBits) != (state_.cc_seq & kSequenceBits)) {
        change_misuse(state_.err_sticky | kCommandMisuse);
        return;
    }
    state_.cc_state = 0;
    state_.command.fill(kUndefinedByte);
    level_changed(EVENT_CTRL);
}

// --- Events

/// DEV-04 for every event except QUEUE.
void Hardware::level_changed(std::uint32_t event) {
    if (loses(event)) {
        record_register(Observed::lost, REG_EV_PENDING, bit(event));
        return;
    }
    state_.events |= bit(event);
    record_register(Observed::pending, REG_EV_PENDING, bit(event));
}

/// DEV-04 for QUEUE, by QUE-01.
void Hardware::queue_level_changed(std::uint32_t queue) {
    if (loses(EVENT_QUEUE)) {
        record_register(Observed::lost, REG_QUEUE_PENDING, bit(queue));
        return;
    }
    state_.queue_events |= bit(queue);
    record_register(Observed::pending, REG_QUEUE_PENDING, bit(queue));
}

/// Whether the test asked to lose this change. That covers one change only.
bool Hardware::loses(std::uint32_t event) {
    const bool lost = (state_.events_to_lose & bit(event)) != 0;
    state_.events_to_lose &= ~bit(event);
    return lost;
}

void Hardware::fire_timer_if_reached() {
    if (state_.timer_on && timer_reached()) {
        state_.timer_on = false;
        record_register(Observed::level, REG_TIMER_ON, 0);
        level_changed(EVENT_TIMER);
    }
}

/// A change of ERR_STICKY by a write. The level of FATAL is the value of the register,
/// so clearing one of several bits is a change of the level too.
void Hardware::change_misuse(std::uint32_t err_sticky) {
    if (err_sticky != state_.err_sticky) {
        state_.err_sticky = err_sticky;
        level_changed(EVENT_FATAL);
    }
}

// --- CPU starts

/// DEV-03 and DEV-06. Everything that is not named here keeps its value. The bank of a
/// discarded transaction is written anew by the next BEGIN.
void Hardware::start_cpu(std::uint32_t cause) {
    state_.start_cause = cause;
    ++state_.boot_count;
    state_.timer_on = false;
    state_.fw_state = 0;
    state_.transaction_open = false;
    state_.events = (bit(EVENT_COUNT) - 1) & ~bit(EVENT_TIMER) & ~bit(EVENT_QUEUE);
    state_.queue_events = all_queues();
    feed_watchdog();
    state_.cpu = Cpu::started;
    record(Observed::cpu_start, 0, cause);
}

void Hardware::feed_watchdog() { state_.watchdog_due_ns = state_.now_ns + kWatchdogNs; }

void Hardware::begin_start_sequence() { state_.cpu = Cpu::running; }

void Hardware::begin_pass() { record(Observed::pass_begin); }

void Hardware::end_pass() { record(Observed::pass_end); }

void Hardware::begin_wait() {
    state_.cpu = Cpu::waiting;
    record(Observed::wait_begin);
}

void Hardware::end_wait() {
    state_.cpu = Cpu::running;
    record(Observed::wait_end);
}

// --- Host, link and injection. The registers that explain a level change before
// the register of the level, and the pending bit comes last.

void Hardware::set_link(bool up, std::uint32_t rate_kbit) {
    const std::uint32_t link_state = up ? kLinkUp : 0;
    const std::uint32_t rate = up ? rate_kbit : state_.link_rate;
    const bool state_changed = link_state != state_.link_state;
    const bool rate_changed = rate != state_.link_rate;
    state_.link_state = link_state;
    state_.link_rate = rate;
    if (state_changed) {
        record_register(Observed::level, REG_LINK_STATE, link_state);
    }
    if (rate_changed) {
        record_register(Observed::level, REG_LINK_RATE, rate);
    }
    if (state_changed || rate_changed) {
        level_changed(EVENT_LINK);
    }
}

void Hardware::set_host_enable(std::uint32_t queue, bool enabled) {
    if (queue >= fixed_.queue_count) {
        fault();
        return;
    }
    if (((state_.queues_enabled & bit(queue)) != 0) == enabled) {
        return;
    }
    state_.queues_enabled ^= bit(queue);
    record_register(Observed::level, queue_register(queue, REG_Q_HOST), enabled ? 1 : 0);
    queue_level_changed(queue);
}

void Hardware::set_driver_ok(std::uint64_t negotiated_features) {
    if ((state_.host_state & kResetReq) != 0) {
        fault();
        return;
    }
    const auto low = static_cast<std::uint32_t>(negotiated_features);
    const auto high = static_cast<std::uint32_t>(negotiated_features >> 32U);
    if (state_.features_negotiated[0] != low) {
        state_.features_negotiated[0] = low;
        record_register(Observed::level, REG_FEAT_DRIVER_LOW, low);
    }
    if (state_.features_negotiated[1] != high) {
        state_.features_negotiated[1] = high;
        record_register(Observed::level, REG_FEAT_DRIVER_HIGH, high);
    }
    if ((state_.host_state & kDriverOk) == 0) {
        state_.host_state |= kDriverOk;
        record_register(Observed::level, REG_HOST_STATE, state_.host_state);
        level_changed(EVENT_HOST);
    }
}

void Hardware::request_reset() {
    if ((state_.host_state & kResetReq) != 0) {
        return;
    }
    state_.host_state = kResetReq;  // DEV-02: DRIVER_OK is cleared by the same change.
    record_register(Observed::level, REG_HOST_STATE, state_.host_state);
    level_changed(EVENT_HOST);
}

void Hardware::post_command(std::span<const std::uint8_t> bytes) {
    if ((state_.cc_state & kSlotFull) != 0 || bytes.size() < kSmallestCommand) {
        fault();
        return;
    }
    const std::size_t stored = std::min(bytes.size(), state_.command.size());
    std::ranges::copy(bytes.first(stored), state_.command.begin());
    ++state_.cc_seq;
    state_.cc_state = (static_cast<std::uint32_t>(stored) << kSlotBytesShift) | kSlotFull |
                      (bytes.size() > stored ? kCommandTruncated : 0);
    record_register(Observed::level, REG_CC_SEQ, state_.cc_seq);
    record_register(Observed::level, REG_CC_STATE, state_.cc_state);
    level_changed(EVENT_CTRL);
}

void Hardware::post_request(std::span<const std::uint8_t> bytes) {
    if ((state_.mb_state & kSlotFull) != 0 || bytes.size() < kSmallestRequest ||
        bytes.size() > kLargestRequest) {
        fault();
        return;
    }
    state_.mb_state = (static_cast<std::uint32_t>(bytes.size()) << kSlotBytesShift) | kSlotFull;
    record_register(Observed::level, REG_MB_STATE, state_.mb_state);
    level_changed(EVENT_MBOX);
}

void Hardware::hold_old_generation(bool on) {
    if (on == state_.old_generation_held) {
        return;
    }
    if (on && state_.transaction_open) {
        fault();
        return;
    }
    state_.old_generation_held = on;
    record_register(Observed::level, REG_TBL_OLDEST, oldest_generation());
    level_changed(EVENT_TABLE);
}

void Hardware::set_misuse(std::uint32_t bits) {
    if ((bits & ~kErrStickyBits) != 0) {
        fault();
        return;
    }
    if ((bits & ~state_.err_sticky) == 0) {
        return;
    }
    state_.err_sticky |= bits;
    record_register(Observed::level, REG_ERR_STICKY, state_.err_sticky);
    level_changed(EVENT_FATAL);
}

void Hardware::raise_event(std::uint32_t event) {
    if (event >= EVENT_COUNT || event == EVENT_QUEUE) {
        fault();
        return;
    }
    state_.events |= bit(event);
    record_register(Observed::pending, REG_EV_PENDING, bit(event));
}

void Hardware::raise_queue(std::uint32_t queue) {
    if (queue >= fixed_.queue_count) {
        fault();
        return;
    }
    state_.queue_events |= bit(queue);
    record_register(Observed::pending, REG_QUEUE_PENDING, bit(queue));
}

void Hardware::lose_next(std::uint32_t event) {
    if (event >= EVENT_COUNT) {
        fault();
        return;
    }
    state_.events_to_lose |= bit(event);
}

void Hardware::restart_cpu(std::uint32_t cause) {
    // Cause 0 is a power-on, which would also lose the retained RAM.
    if (cause == kPowerOn || cause > kPanic) {
        fault();
        return;
    }
    start_cpu(cause);
}

// --- Record

void Hardware::close() {
    record(Observed::closed);
    state_.closed = true;
}

void Hardware::fault(std::uint32_t address) { record(Observed::fault, address); }

void Hardware::record_register(Observed kind, std::uint32_t offset, std::uint32_t value) {
    record(kind, REGISTER_BASE + offset, value);
}

void Hardware::record(Observed kind, std::uint32_t address, std::uint32_t value) {
    // A use after the end must not look like a complete record.
    const Observed recorded = state_.closed ? Observed::fault : kind;
    observer_->observe({.number = state_.entries,
                        .time_ns = state_.now_ns,
                        .address = address,
                        .value = value,
                        .kind = recorded});
    ++state_.entries;
}

}  // namespace nic
