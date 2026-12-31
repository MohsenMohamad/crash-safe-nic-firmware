#include "model/hardware.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <random>
#include <span>
#include <utility>

#include "interface/registers.h"
#include "interface/settings.h"
#include "model/classifier.hpp"
#include "model/device_bits.hpp"
#include "model/limiter.hpp"
#include "model/settings.hpp"
#include "model/virtqueue.hpp"

namespace nic {
namespace {

struct Parameters {
    Sizes sizes;
    std::uint32_t link_rate_kbit = 0;
    std::uint32_t ring_entries = 0;
    std::uint32_t transmit_places = 0;  // By DEV-07.
};

constexpr Parameters kPrimary{.sizes = {.pairs = 4, .unicast_entries = 16, .multicast_entries = 32},
                              .link_rate_kbit = 10'000'000,
                              .ring_entries = 256,
                              .transmit_places = 8};
constexpr Parameters kSmall{.sizes = {.pairs = 2, .unicast_entries = 2, .multicast_entries = 2},
                            .link_rate_kbit = 1'000'000,
                            .ring_entries = 8,
                            .transmit_places = 2};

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
constexpr std::uint32_t kErrStickyBits = 0x1F;
constexpr std::uint32_t kSlotFull = 1U << 0U;
constexpr std::uint32_t kCommandTruncated = 1U << 1U;
constexpr std::uint32_t kSlotBytesShift = 16;

constexpr std::size_t kLargestFrame = 65'535;   // That a test can send.
constexpr std::uint32_t kCtrlVlan = 1U << 19U;  // In the low word of FEAT_DRIVER.

// Fixed fields of the configuration space.
constexpr std::uint32_t kUnknownSpeed = 0xFFFFFFFF;
constexpr std::uint32_t kUnknownDuplex = 0xFF;
constexpr std::uint32_t kKeyBytes = 40;
constexpr std::uint32_t kTableEntries = 128;
constexpr std::uint32_t kHashTypes = 0x3F;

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
constexpr std::uint32_t kStatusShift = 16;
constexpr std::uint64_t kAccessNs = 100;
constexpr std::uint64_t kNsPerUs = 1'000;
constexpr std::uint64_t kNsPerS = 1'000'000'000;
constexpr std::uint64_t kWatchdogNs = 100'000'000;

constexpr std::uint32_t bit(std::uint32_t number) { return std::uint32_t{1} << number; }

constexpr std::uint32_t hw_caps(const Sizes& sizes, std::uint8_t version) {
    return sizes.pairs | (std::uint32_t{version} << 8U) | (sizes.unicast_entries << 16U) |
           (sizes.multicast_entries << 24U);
}

}  // namespace

Hardware::Hardware(Profile profile, const PowerOn& options, Observer& observer)
    : observer_{&observer}, timing_{options.timing}, wire_{options.wire} {
    const Parameters& parameters = profile == Profile::primary ? kPrimary : kSmall;
    fixed_ = {
        .hw_id = options.hw_id.value_or(kHwId),
        .hw_caps = options.hw_caps.value_or(
            hw_caps(parameters.sizes, options.interface_version.value_or(kInterfaceVersion))),
        .sizes = parameters.sizes,
        .queue_count = (2 * parameters.sizes.pairs) + 1,
        .ring_entries = parameters.ring_entries,
        .transmit_places = parameters.transmit_places,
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
    std::uint64_t due = state_.watchdog_due_ns;
    if (state_.timer_on) {
        const std::uint32_t ticks = timer_reached() ? 0 : state_.timer_cmp - time_us();
        due = std::min(
            due, ticks == 0 ? state_.now_ns : ((state_.now_ns / kNsPerUs) + ticks) * kNsPerUs);
    }
    if (!state_.arrivals.empty()) {
        due = std::min(due, state_.arrivals.begin()->first.time_ns);
    }
    due = std::min({due, next_completion_ns(), next_release_ns(), next_notification_ns()});
    // Something that had to wait for its turn can have been due before.
    return work_waiting() ? state_.now_ns : std::max(due, state_.now_ns);
}

void Hardware::advance_to(std::uint64_t time_ns) {
    for (std::uint64_t due = next_due_ns(); due < time_ns; due = next_due_ns()) {
        state_.now_ns = due;
        settle();
        while (start_next_frame()) {
        }
    }
    state_.now_ns = time_ns;
}

/// The order of BEH-01.
void Hardware::settle() {
    complete();
    fire_timer_if_reached();
    while (next_release_ns() <= state_.now_ns) {
        release_held_chains();
        complete();
    }
    report_due_chains();  // After every chain that is used at this time.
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
    settle();                               // What before() has made due now.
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
    note_read(access.address, access.value);
}

/// Remembers what decides later whether a race explains a refused queue command.
void Hardware::note_read(std::uint32_t address, std::uint32_t value) {
    const std::uint32_t offset = address - REGISTER_BASE;
    if (offset == REG_HOST_STATE) {
        state_.seen_host_state = value;
        state_.reset_since_seen = false;
        return;
    }
    const std::uint32_t queue = (offset - REG_QUEUE_BASE) / REG_QUEUE_STRIDE;
    if (offset < REG_QUEUE_BASE || queue >= fixed_.queue_count) {
        return;
    }
    if (offset == queue_register(queue, REG_Q_STATE)) {
        state_.queues.at(queue).seen_state = value;
    } else if (offset == queue_register(queue, REG_Q_HOST)) {
        state_.queues.at(queue).seen_host = value;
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
            break;
    }
    if (offset >= REG_COUNTER_BASE &&
        offset - REG_COUNTER_BASE < COUNTERS * sizeof(std::uint32_t)) {
        return state_.counters.at((offset - REG_COUNTER_BASE) / sizeof(std::uint32_t));
    }
    const std::uint32_t queue = (offset - REG_QUEUE_BASE) / REG_QUEUE_STRIDE;
    if (offset < REG_QUEUE_BASE || queue >= fixed_.queue_count) {
        return std::nullopt;
    }
    return load_queue_register(queue, (offset - REG_QUEUE_BASE) % REG_QUEUE_STRIDE);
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
            show_status(value & kLinkUp);
            return true;
        case REG_CC_DONE:
            finish_command(value);
            return true;
        case REG_TBL_CTL:
            control_table(value);
            return true;
        case REG_RESET_DONE:
            if (value == 1) {
                finish_reset();
            }
            return true;
        default:
            break;
    }
    const std::uint32_t queue = (offset - REG_QUEUE_BASE) / REG_QUEUE_STRIDE;
    if (offset < REG_QUEUE_BASE || queue >= fixed_.queue_count) {
        return false;
    }
    return store_queue_register(queue, (offset - REG_QUEUE_BASE) % REG_QUEUE_STRIDE, value);
}

/// RESET_DONE, by QUE-05.
void Hardware::finish_reset() {
    const bool stopped = std::ranges::all_of(
        state_.queues, [](const VirtQueue& queue) { return queue.state == QueueState::disabled; });
    if ((state_.host_state & RESET_REQ) == 0 || !stopped) {
        change_misuse(state_.err_sticky | RESET_MISUSE);
        return;
    }
    state_.host_state &= ~RESET_REQ;
    level_changed(EVENT_HOST);
}

/// HIF-04. A change that is taken back counts too, because the driver may have read it.
void Hardware::show_status(std::uint32_t status) {
    if (status == state_.host_status) {
        return;
    }
    state_.host_status = status;
    if ((state_.host_state & DRIVER_OK) != 0) {
        record(Observed::config_notify);
    } else {
        state_.status_unreported = state_.driver_was_reset;
    }
}

std::uint32_t Hardware::ev_pending() const {
    return state_.events | (state_.queue_events != 0 ? bit(EVENT_QUEUE) : 0);
}

std::uint32_t Hardware::all_queues() const { return bit(fixed_.queue_count) - 1; }

bool Hardware::host_enabled(std::uint32_t queue) const {
    return (state_.queues_enabled & bit(queue)) != 0;
}

std::uint32_t Hardware::oldest_generation() const {
    const std::uint32_t held =
        state_.holders.at(1 - state_.active_bank) != 0 ? state_.tbl_gen - 1 : state_.tbl_gen;
    return state_.old_generation_held ? held - 1 : held;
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
        change_misuse(state_.err_sticky | SETTINGS_MISUSE);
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
        change_misuse(state_.err_sticky | SETTINGS_MISUSE);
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
        if (oldest_generation() != state_.tbl_gen) {
            level_changed(EVENT_TABLE);
        }
        report_due_chains();  // TBL-02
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

bool Hardware::slot_full() const { return (state_.cc_state & kSlotFull) != 0; }

/// `bytes` is what the window shows of the command.
void Hardware::fill_slot(std::span<const std::uint8_t> bytes, bool truncated) {
    std::ranges::copy(bytes, state_.command.begin());
    ++state_.cc_seq;
    state_.cc_state = (static_cast<std::uint32_t>(bytes.size()) << kSlotBytesShift) | kSlotFull |
                      (truncated ? kCommandTruncated : 0);
    record_register(Observed::level, REG_CC_SEQ, state_.cc_seq);
    record_register(Observed::level, REG_CC_STATE, state_.cc_state);
    level_changed(EVENT_CTRL);
}

void Hardware::empty_slot() {
    state_.cc_state = 0;
    state_.command.fill(kUndefinedByte);
    level_changed(EVENT_CTRL);
}

/// CC_DONE. The status byte of an injected command is only in the record of the write.
void Hardware::finish_command(std::uint32_t value) {
    if (!slot_full() || (value & kSequenceBits) != (state_.cc_seq & kSequenceBits)) {
        change_misuse(state_.err_sticky | SLOT_MISUSE);
        return;
    }
    empty_slot();
    finish_control_chain(static_cast<std::uint8_t>(value >> kStatusShift));
}

// --- Received frames

bool Hardware::start_next_frame() {
    if (state_.arrivals.empty() || state_.arrivals.begin()->first.time_ns > state_.now_ns) {
        return false;
    }
    auto frame = state_.arrivals.extract(state_.arrivals.begin());
    const std::uint64_t number = frame.key().frame;
    // RXC-02: this moment decides everything about the frame.
    const std::uint32_t result =
        classify(frame.mapped().bytes, state_.banks.at(state_.active_bank), fixed_.sizes,
                 {.link_up = state_.link_state == kLinkUp,
                  .vlan_negotiated = (state_.features_negotiated[0] & kCtrlVlan) != 0});
    state_.classifications.emplace(
        Due{.time_ns = state_.now_ns + frame.mapped().classify_ns, .frame = number},
        Classification{.bank = state_.active_bank,
                       .result = result,
                       .bytes = std::move(frame.mapped().bytes)});
    ++state_.holders.at(state_.active_bank);
    count(Counter::rx_received);
    record(Observed::classify_begin, static_cast<std::uint32_t>(number), state_.tbl_gen);
    // BEH-01: an end at this time comes before the next arrival.
    complete();
    return true;
}

void Hardware::end_classifications() {
    while (!state_.classifications.empty() &&
           state_.classifications.begin()->first.time_ns <= state_.now_ns) {
        auto frame = state_.classifications.extract(state_.classifications.begin());
        const std::uint64_t number = frame.key().frame;
        Classification& own = frame.mapped();
        record(Observed::classify_end, static_cast<std::uint32_t>(number), own.result);
        if (own.result >= DROP_BASE) {
            ++state_.counters.at(own.result - DROP_BASE);
            release_generation(own.bank);
            continue;
        }
        state_.classified.push_back({.frame = {.number = number, .bank = own.bank},
                                     .pair = own.result,
                                     .bytes = std::move(own.bytes)});
    }
}

/// A frame is dropped or its chain has ended.
void Hardware::release_generation(std::uint32_t bank) {
    const std::uint32_t oldest = oldest_generation();
    --state_.holders.at(bank);
    oldest_generation_moved(oldest);
}

void Hardware::count(Counter counter) { ++state_.counters.at(std::to_underlying(counter)); }

/// The level of TABLE is whether TBL_OLDEST equals TBL_GEN, not the value of the register.
void Hardware::oldest_generation_moved(std::uint32_t before) {
    const std::uint32_t oldest = oldest_generation();
    if (oldest == before) {
        return;
    }
    record_register(Observed::level, REG_TBL_OLDEST, oldest);
    if ((oldest == state_.tbl_gen) != (before == state_.tbl_gen)) {
        level_changed(EVENT_TABLE);
    }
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
    if (host_enabled(queue) == enabled) {
        return;
    }
    state_.queues_enabled ^= bit(queue);
    record_register(Observed::level, queue_register(queue, REG_Q_HOST), enabled ? 1 : 0);
    queue_level_changed(queue);
}

void Hardware::set_driver_ok(std::uint64_t negotiated_features) {
    // FEAT_DRIVER changes only when DRIVER_OK rises.
    if ((state_.host_state & (RESET_REQ | DRIVER_OK)) != 0) {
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
    state_.host_state |= DRIVER_OK;
    record_register(Observed::level, REG_HOST_STATE, state_.host_state);
    level_changed(EVENT_HOST);
    if (std::exchange(state_.status_unreported, false)) {
        record(Observed::config_notify);  // HIF-04
    }
}

void Hardware::request_reset() {
    if ((state_.host_state & RESET_REQ) != 0) {
        return;
    }
    state_.host_state = RESET_REQ;  // DEV-02: DRIVER_OK is cleared by the same change.
    state_.reset_since_seen = true;
    state_.driver_was_reset = true;
    state_.status_unreported = false;
    record_register(Observed::level, REG_HOST_STATE, state_.host_state);
    level_changed(EVENT_HOST);
}

void Hardware::post_command(std::span<const std::uint8_t> bytes) {
    if (slot_full() || bytes.size() < kSmallestCommand) {
        fault();
        return;
    }
    const std::size_t stored = std::min(bytes.size(), state_.command.size());
    fill_slot(bytes.first(stored), bytes.size() > stored);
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

std::uint64_t Hardware::receive(std::span<const std::uint8_t> bytes, std::uint64_t arrival_ns,
                                std::uint64_t classify_ns) {
    if (bytes.size() > kLargestFrame || arrival_ns < state_.now_ns ||
        classify_ns > std::numeric_limits<std::uint64_t>::max() - arrival_ns) {
        fault();
        return state_.frames;
    }
    state_.arrivals.emplace(
        Due{.time_ns = arrival_ns, .frame = state_.frames},
        Arrival{.bytes = {bytes.begin(), bytes.end()}, .classify_ns = classify_ns});
    return state_.frames++;
}

void Hardware::read_config() {
    const Bank& active = state_.banks.at(state_.active_bank);
    const std::array<std::uint32_t, 6> words{
        active.word(SET_MAC_LOW),
        active.word(SET_MAC_HIGH) | (state_.host_status << 16U),
        fixed_.sizes.pairs,  // And MTU 0.
        kUnknownSpeed,
        kUnknownDuplex | (kKeyBytes << 8U) | (kTableEntries << 16U),
        kHashTypes,
    };
    for (std::uint32_t i = 0; i < words.size(); ++i) {
        record(Observed::config_read, i * 4, words.at(i));
    }
}

/// 0 for a word that the profile does not have, because this call leaves no entry.
std::uint32_t Hardware::active_word(std::uint32_t offset) const {
    if (offset % sizeof(std::uint32_t) != 0 || !stored_bits(offset, fixed_.sizes)) {
        return 0;
    }
    return state_.banks.at(state_.active_bank).word(offset);
}

void Hardware::hold_old_generation(bool on) {
    if (on == state_.old_generation_held) {
        return;
    }
    if (on && state_.transaction_open) {
        fault();
        return;
    }
    const std::uint32_t oldest = oldest_generation();
    state_.old_generation_held = on;
    oldest_generation_moved(oldest);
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

void Hardware::restore(const State& state) {
    const std::uint64_t entries = state_.entries;
    state_ = state;
    state_.entries = entries;
}

void Hardware::fault(std::uint32_t address) const { record(Observed::fault, address); }

void Hardware::record_register(Observed kind, std::uint32_t offset, std::uint32_t value) const {
    record(kind, REGISTER_BASE + offset, value);
}

void Hardware::record(Observed kind, std::uint32_t address, std::uint32_t value,
                      std::uint64_t guest) const {
    // A use after the end must not look like a complete record.
    const Observed recorded = state_.closed ? Observed::fault : kind;
    observer_->observe({.number = state_.entries,
                        .time_ns = state_.now_ns,
                        .address = address,
                        .value = value,
                        .kind = recorded,
                        .guest = guest});
    ++state_.entries;
}

}  // namespace nic
