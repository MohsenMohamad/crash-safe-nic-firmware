#include "card.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <tuple>
#include <utility>
#include <vector>

#include "host/checks/bank.hpp"
#include "host/checks/limits.hpp"
#include "host/checks/settings_view.hpp"
#include "host/checks/spec.hpp"
#include "host/reference/classifier.hpp"
#include "host/reference/settings.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/settings.h"
#include "interface/testbench.hpp"

namespace rehearsal {

namespace spec = nic::checks::spec;
using nic::Observed;
using nic::reference::Settings;

namespace {

constexpr std::uint32_t kWord = 4;
constexpr std::size_t kBankWords = 0x160;

// The order of BEH-01 at one time
constexpr std::uint32_t kEnd = 0;
constexpr std::uint32_t kOperation = 1;
constexpr std::uint32_t kWire = 2;
constexpr std::uint32_t kLimiter = 3;
constexpr std::uint32_t kTimer = 4;
constexpr std::uint32_t kCoalescing = 5;
constexpr std::uint32_t kWatchdog = 6;
constexpr std::uint32_t kArrival = 7;

nic::reference::Limits limits_of(const spec::Numbers& numbers) {
    return {.pairs = numbers.pairs, .unicast = numbers.unicast, .multicast = numbers.multicast};
}

std::uint32_t low_word(const nic::reference::Address& address) {
    return address[0] | (std::uint32_t{address[1]} << 8U) | (std::uint32_t{address[2]} << 16U) |
           (std::uint32_t{address[3]} << 24U);
}

std::uint32_t high_word(const nic::reference::Address& address) {
    return address[4] | (std::uint32_t{address[5]} << 8U);
}

}  // namespace

std::vector<std::uint32_t> encode(const Settings& settings) {
    std::vector<std::uint32_t> words(kBankWords);
    const auto word = [&](std::uint32_t offset) -> std::uint32_t& {
        return words.at(offset / kWord);
    };
    const auto flag = [](bool on, std::uint32_t bit) { return on ? 1U << bit : 0U; };
    word(SET_RX_MODE) = flag(settings.promiscuous, 0) | flag(settings.all_multicast, 1) |
                        flag(settings.unicast_overflow, 2) | flag(settings.multicast_overflow, 3);
    word(SET_PAIRS) = settings.pairs;
    word(SET_MAC_LOW) = low_word(settings.mac);
    word(SET_MAC_HIGH) = high_word(settings.mac);
    const auto list = [&](const std::vector<nic::reference::Address>& entries, std::uint32_t count,
                          std::uint32_t base) {
        word(count) = static_cast<std::uint32_t>(entries.size());
        for (const auto& entry : entries) {
            word(base) = low_word(entry);
            word(base + kWord) = high_word(entry);
            base += SET_FILTER_STRIDE;
        }
    };
    list(settings.unicast, SET_UNICAST_COUNT, SET_UNICAST);
    list(settings.multicast, SET_MULTICAST_COUNT, SET_MULTICAST);
    for (const std::uint32_t vlan : settings.vlans) {
        word(SET_VLAN + (vlan / 32 * kWord)) |= 1U << (vlan % 32);
    }
    for (const auto& [queue, value] : settings.coalescing) {
        const std::uint32_t place = SET_COALESCING + (queue * SET_COALESCING_STRIDE);
        word(place + SET_MAX_PACKETS) = value.packets;
        word(place + SET_MAX_USECS) = value.usecs;
    }
    if (settings.rss) {
        const auto& rss = *settings.rss;
        const auto byte = [&](std::uint32_t offset, std::uint32_t value) {
            word(offset / kWord * kWord) |= value << (offset % kWord * 8);
        };
        const auto mask = static_cast<std::uint32_t>(rss.table.size() - 1);
        word(SET_RSS) = 1U | (mask << 8U) | (rss.unclassified << 16U);
        for (const auto type : rss.types) {
            word(SET_HASH_TYPES) |= 1U << std::to_underlying(type);
        }
        for (std::uint32_t i = 0; i < rss.key.size(); ++i) {
            byte(SET_RSS_KEY + i, rss.key.at(i));
        }
        for (std::uint32_t i = 0; i <= mask; ++i) {
            byte(SET_RSS_TABLE + i, rss.table[i]);
        }
    }
    return words;
}

std::uint32_t reserved_bits(std::uint32_t offset) {
    switch (offset) {
        case SET_RX_MODE:
            return 0xFFFFFFF0;
        case SET_MAC_HIGH:
            return 0xFFFF0000;
        case SET_RSS:
            return 0x000000FE;
        default:
            // Bytes 4 and 5 of an entry.
            return offset >= SET_UNICAST && offset % SET_FILTER_STRIDE == SET_FILTER_HIGH
                       ? 0xFFFF0000
                       : 0;
    }
}

Card::Card(nic::Profile profile, const nic::PowerOn& options, nic::Observer& observer,
           const Habits& habits)
    : numbers_{spec::numbers(profile)},
      first_time_us_{options.time_us},
      capabilities_{options.hw_caps.value_or(
          numbers_.pairs | (std::uint32_t{options.interface_version.value_or(1)} << 8U) |
          (numbers_.unicast << 16U) | (numbers_.multicast << 24U))},
      identity_{options.hw_id.value_or(0x4E494331)},
      observer_{&observer},
      habits_{habits},
      random_{options.retained_seed},
      rate_{numbers_.link_rate_kbit},
      retained_(RETAINED_SIZE / kWord),
      command_number_{options.cc_seq},
      generation_{options.tbl_gen},
      engine_{numbers_, options, habits, *this} {
    std::ranges::generate(retained_, [&] { return static_cast<std::uint32_t>(random_()); });
    banks_[0] = encode(
        nic::reference::reset_settings(limits_of(numbers_), nic::reference::kFactoryAddress));
    banks_[1] = banks_[0];
}

void Card::watch(nic::Scheduler& scheduler, nic::Stimulus& stimulus) {
    scheduler_ = &scheduler;
    stimulus_ = &stimulus;
}

void Card::record(Observed kind, std::uint32_t address, std::uint32_t value, std::uint64_t guest) {
    observer_->observe({.number = entries_++,
                        .time_ns = now_ns_,
                        .address = address,
                        .value = value,
                        .kind = kind,
                        .guest = guest});
}

// Levels and events

void Card::set_bit(std::uint32_t event, std::optional<std::uint32_t> queue) {
    const std::uint32_t address = spec::reg(queue ? REG_QUEUE_PENDING : REG_EV_PENDING);
    const std::uint32_t value = 1U << queue.value_or(event);
    if (((lose_ >> event) & 1U) != 0) {
        lose_ &= ~(1U << event);
        record(Observed::lost, address, value);
        return;
    }
    record(Observed::pending, address, value);
    (queue ? queues_ : events_) |= value;
}

/// The order of the entries of one change is free.
void Card::changed(std::uint32_t event, const std::vector<Level>& levels,
                   std::optional<std::uint32_t> queue) {
    const bool bit_first = habits_.seed % 2 == 1;
    if (bit_first) {
        set_bit(event, queue);
    }
    for (const Level& level : levels) {
        record(Observed::level, spec::reg(level.offset), level.value);
    }
    if (!bit_first) {
        set_bit(event, queue);
    }
}

void Card::set_link(bool up, std::uint32_t rate_kbit) {
    std::vector<Level> levels;
    if (up != (link_ == 1)) {
        link_ = up ? 1 : 0;
        levels.push_back({.offset = REG_LINK_STATE, .value = link_});
    }
    if (up && rate_kbit != rate_) {
        rate_ = rate_kbit;
        levels.push_back({.offset = REG_LINK_RATE, .value = rate_});
    }
    if (!levels.empty()) {
        changed(EVENT_LINK, levels);
    }
}

void Card::set_host_enable(std::uint32_t queue, bool enabled) {
    if (queue >= numbers_.queues()) {
        impossible();
        return;
    }
    const std::uint32_t value = enabled ? 1 : 0;
    if (enabled_.at(queue) != value) {
        enabled_.at(queue) = value;
        if (has("M-37")) {
            record(Observed::level, spec::queue_reg(queue, REG_Q_HOST), value);
            return;
        }
        changed(
            EVENT_QUEUE,
            {{.offset = REG_QUEUE_BASE + (queue * REG_QUEUE_STRIDE) + REG_Q_HOST, .value = value}},
            queue);
    }
}

void Card::set_driver_ok(std::uint64_t features) {
    if (host_state_ != 0) {
        impossible();
        return;
    }
    host_state_ = 2;
    std::vector<Level> levels;
    if (features != features_) {
        features_ = features;
        levels = {
            {.offset = REG_FEAT_DRIVER_LOW, .value = static_cast<std::uint32_t>(features)},
            {.offset = REG_FEAT_DRIVER_HIGH, .value = static_cast<std::uint32_t>(features >> 32U)}};
    }
    levels.push_back({.offset = REG_HOST_STATE, .value = host_state_});
    changed(EVENT_HOST, levels);
    if (std::exchange(link_owed_, false) && !has("no notice at DRIVER_OK")) {
        record(Observed::config_notify, 0, 0);
    }
}

void Card::request_reset() {
    if (host_state_ != 1) {
        host_state_ = has("M-06") ? host_state_ | 1U : 1;
        reset_unseen_ = true;
        reset_asked_ = true;
        link_owed_ = false;
        changed(EVENT_HOST, {{.offset = REG_HOST_STATE, .value = host_state_}});
    }
}

void Card::post_command(std::span<const std::uint8_t> bytes) {
    if (slot_ != 0 || bytes.size() < 2) {
        impossible();
        return;
    }
    command_.assign(bytes.begin(), bytes.end());
    const auto size = static_cast<std::uint32_t>(std::min<std::size_t>(bytes.size(), COMMAND_SIZE));
    slot_ = nic::checks::full_slot(size) | (bytes.size() > size ? 2U : 0U);
    ++command_number_;
    changed(EVENT_CTRL, {{.offset = REG_CC_SEQ, .value = command_number_},
                         {.offset = REG_CC_STATE, .value = slot_}});
}

void Card::post_request(std::span<const std::uint8_t> bytes) {
    if (mailbox_ != 0) {
        impossible();
        return;
    }
    mailbox_ = nic::checks::full_slot(static_cast<std::uint32_t>(bytes.size()));
    changed(EVENT_MBOX, {{.offset = REG_MB_STATE, .value = mailbox_}});
}

std::uint32_t Card::active_word(std::uint32_t offset) const {
    return banks_.at(active_).at(offset / kWord);
}

void Card::read_config() {
    const std::array<std::uint32_t, 6> words = {active_word(SET_MAC_LOW),
                                                active_word(SET_MAC_HIGH) | (status_ << 16U),
                                                numbers_.pairs,
                                                0xFFFFFFFF,
                                                0x008028FF,
                                                0x3F};
    for (std::uint32_t i = 0; i < words.size(); ++i) {
        record(Observed::config_read, i * kWord, words.at(i));
    }
}

void Card::hold_old_generation(bool on) {
    if (on && open_) {
        impossible();
        return;
    }
    const bool idle = oldest() == generation_;
    if (holds_ == on) {
        return;
    }
    holds_ = on;
    const std::vector<Level> levels = {{.offset = REG_TBL_OLDEST, .value = oldest()}};
    if (idle != (oldest() == generation_)) {
        changed(EVENT_TABLE, levels);
    } else {
        record(Observed::level, spec::reg(REG_TBL_OLDEST), oldest());
    }
}

void Card::set_misuse(std::uint32_t bits) {
    if ((misuse_ | bits) == misuse_) {
        return;
    }
    const bool silent = has("M-73") && misuse_ != 0;
    misuse_ |= bits;
    if (silent) {
        record(Observed::level, spec::reg(REG_ERR_STICKY), misuse_);
    } else {
        changed(EVENT_FATAL, {{.offset = REG_ERR_STICKY, .value = misuse_}});
    }
}

void Card::raise_event(std::uint32_t event) {
    record(Observed::pending, spec::reg(REG_EV_PENDING), 1U << event);
    events_ |= 1U << event;
}

void Card::raise_queue(std::uint32_t queue) {
    record(Observed::pending, spec::reg(REG_QUEUE_PENDING), 1U << queue);
    queues_ |= 1U << queue;
}

void Card::lose_next(std::uint32_t event) { lose_ |= 1U << event; }

void Card::restart_cpu(std::uint32_t cause) {
    if (cause < 1 || cause > 3) {
        impossible();
        return;
    }
    start_cpu(cause);
    restarted_ = true;
}

void Card::start_cpu(std::uint32_t cause) {
    record(Observed::cpu_start, 0, cause);
    cause_ = cause;
    ++starts_;
    timer_ns_ = kNever;
    state_ = 0;
    events_ = spec::kEventsAfterStart & spec::kClearableEvents;
    queues_ = numbers_.queue_mask();
    watchdog_ns_ = now_ns_ + spec::kWatchdogNs;
    open_ = false;
}

bool Card::take_restart() { return std::exchange(restarted_, false); }

// Frames

std::uint32_t Card::oldest() const {
    if (has("M-07") && !holds_) {
        std::uint32_t smallest = generation_;
        for (const Frame& frame : frames_) {
            smallest = frame.begun ? std::min(smallest, frame.generation) : smallest;
        }
        return smallest;
    }
    std::uint32_t age = 0;
    for (const Frame& frame : frames_) {
        if (frame.begun) {
            age = std::max(age, generation_ - frame.generation);
        }
    }
    return generation_ - age - (holds_ ? 1 : 0);
}

std::uint64_t Card::receive(std::span<const std::uint8_t> bytes, std::uint64_t arrival_ns,
                            std::uint64_t classify_ns) {
    // A refused frame gets no number, and nobody uses the one that comes back.
    if (arrival_ns < now_ns_ || bytes.size() > nic::checks::kLargestFrame) {
        impossible();
        return next_frame_;
    }
    frames_.push_back({.number = next_frame_,
                       .bytes = {bytes.begin(), bytes.end()},
                       .arrival_ns = arrival_ns,
                       .end_ns = arrival_ns + classify_ns,
                       .conditions = {},
                       .bank = {}});
    return next_frame_++;
}

void Card::begin_frame(Frame& frame) {
    frame.begun = true;
    frame.generation = generation_;
    frame.conditions = {.link_up = link_ == 1, .vlan_filter = ((features_ >> 19U) & 1U) != 0};
    frame.bank = banks_.at(active_);
    record(Observed::classify_begin, frame.number, frame.generation);
    engine_.count_arrival();
}

/// The answer of the reference model, unless a defect is planted.
/// What a classifier with a planted defect takes the bytes for.
std::vector<std::uint8_t> Card::misread(std::vector<std::uint8_t> bytes,
                                        const Settings& settings) const {
    constexpr std::size_t kWholeHeaders = 38;
    if (bytes.size() < kWholeHeaders) {
        return bytes;
    }
    const bool ipv4 = bytes[12] == 0x08 && bytes[13] == 0x00;
    if (has("M-27") && ipv4) {
        std::swap_ranges(bytes.begin() + 26, bytes.begin() + 30, bytes.begin() + 30);
        std::swap_ranges(bytes.begin() + 34, bytes.begin() + 36, bytes.begin() + 36);
    }
    if (has("M-28") && ipv4 && settings.rss &&
        settings.rss->types.contains(nic::reference::HashType::ipv4)) {
        bytes[23] = 1;  // a protocol without ports
    }
    if (has("M-43") && bytes[12] == 0x81) {
        bytes[16] = 0x81;
    }
    if (has("M-44") && ipv4) {
        bytes[20] &= 0xDF;
    }
    if (has("M-70")) {
        for (const auto& list : {settings.unicast, settings.multicast}) {
            for (const auto& address : list) {
                if (std::ranges::equal(std::span{address}.first(4), std::span{bytes}.first(4))) {
                    std::ranges::copy(address, bytes.begin());
                }
            }
        }
    }
    if (has("M-74") && ipv4) {
        bytes[14] = 0x45;
    }
    return bytes;
}

std::uint32_t Card::outcome_of(const Frame& frame) const {
    auto conditions = frame.conditions;
    if (has("M-72")) {
        conditions.link_up = link_ == 1;
    }
    Settings settings = nic::checks::decode(frame.bank, limits_of(numbers_)).settings;
    if (has("M-09")) {
        settings.rss = nic::checks::decode(banks_.at(active_), limits_of(numbers_)).settings.rss;
    }
    if (has("M-08")) {
        conditions.vlan_filter = conditions.vlan_filter || settings.promiscuous;
        const bool tagged = frame.bytes.size() >= 18 && frame.bytes[12] == 0x81;
        if (settings.promiscuous && tagged) {
            return nic::DROP_BASE + 5;
        }
    }
    if (has("M-52") && !settings.rss) {
        return 0;
    }
    const std::vector<std::uint8_t> bytes = misread(frame.bytes, settings);
    if (has("M-56") && bytes.size() >= 14 && bytes.size() < 18 && bytes[12] == 0x81 &&
        conditions.vlan_filter) {
        return nic::DROP_BASE + 5;
    }
    if (has("M-71") && settings.rss) {
        settings.rss->types.erase(nic::reference::HashType::udpv6);
    }
    const auto outcome = nic::reference::classify(bytes, conditions, settings);
    return outcome.drop ? nic::DROP_BASE + std::to_underlying(*outcome.drop) : outcome.pair;
}

void Card::end_frame(std::uint32_t number) {
    const auto frame = std::ranges::find(frames_, number, &Frame::number);
    const std::uint32_t outcome = outcome_of(*frame);
    frame->ended = true;
    record(Observed::classify_end, number, outcome);
    if (habits_.part >= 1) {
        engine_.deliver(number, outcome, frame->bytes);
    } else {
        release(number);
    }
}

/// Nothing needs the settings of this frame any longer.
void Card::release(std::uint32_t frame) {
    const std::uint32_t before = oldest();
    std::erase_if(frames_, [&](const Frame& each) { return each.number == frame; });
    if (oldest() == before) {
        return;
    }
    const Level level{.offset = REG_TBL_OLDEST, .value = oldest()};
    if (before != generation_ && oldest() == generation_) {
        changed(EVENT_TABLE, {level});
    } else {
        record(Observed::level, spec::reg(level.offset), level.value);
    }
}

// Time

Card::Due Card::next_due(bool arrivals) const {
    Due next;
    const auto consider = [&](const Due& due) {
        if (std::tie(due.time_ns, due.order, due.frame) <
            std::tie(next.time_ns, next.order, next.frame)) {
            next = due;
        }
    };
    for (const Frame& frame : frames_) {
        if (frame.ended) {
            continue;
        }
        if (frame.begun) {
            // An end comes first. So a frame without duration ends before the next one starts.
            consider({.time_ns = frame.end_ns, .order = kEnd, .frame = frame.number});
        } else if (arrivals) {
            consider({.time_ns = frame.arrival_ns, .order = kArrival, .frame = frame.number});
        }
    }
    if (const Engine::Due due = engine_.next_due(); due.time_ns != kNever) {
        std::uint32_t order = kOperation;
        if (due.kind == Engine::Kind::wire) {
            order = kWire;
        } else if (due.kind == Engine::Kind::limiter) {
            order = kLimiter;
        } else if (due.kind == Engine::Kind::coalescing) {
            // Among the timers there is no order, but no other one may come first.
            const bool first = habits_.seed % 4 >= 2 || has("timer before the used index") ||
                               habits_.freedom == "timer ahead of the other timers";
            order = first ? kLimiter : kCoalescing;
        }
        consider({.time_ns = due.time_ns, .order = order, .of_queues = due});
    }
    consider({.time_ns = timer_ns_, .order = kTimer});
    consider({.time_ns = watchdog_ns_, .order = kWatchdog});
    return next;
}

void Card::apply(const Due& due) {
    now_ns_ = std::max(now_ns_, due.time_ns);
    switch (due.order) {
        case kOperation:
        case kWire:
        case kLimiter:
        case kCoalescing:
            engine_.apply(due.of_queues);
            break;
        case kTimer:
            timer_ns_ = kNever;
            changed(EVENT_TIMER, {{.offset = REG_TIMER_ON, .value = 0}});
            break;
        case kWatchdog:
            start_cpu(1);
            restarted_ = true;
            break;
        case kArrival:
            begin_frame(*std::ranges::find(frames_, due.frame, &Frame::number));
            break;
        default:
            end_frame(due.frame);
            break;
    }
}

void Card::sleep_until(std::uint64_t time_ns) {
    while (events() == 0) {
        const Due due = next_due(true);
        if (due.time_ns >= time_ns) {
            now_ns_ = std::max(now_ns_, time_ns);
            return;
        }
        apply(due);
    }
    if (has("arrivals before the wake")) {
        settle_with_arrivals();
    }
}

void Card::pass_time_until(std::uint64_t time_ns) {
    for (Due due = next_due(true); due.time_ns < time_ns; due = next_due(true)) {
        apply(due);
    }
    now_ns_ = std::max(now_ns_, time_ns);
}

void Card::settle() {
    for (Due due = next_due(false); due.time_ns <= now_ns_; due = next_due(false)) {
        apply(due);
    }
}

void Card::settle_with_arrivals() {
    for (Due due = next_due(true); due.time_ns <= now_ns_; due = next_due(true)) {
        apply(due);
    }
}

// Accesses

void Card::access(const nic::Access& access, const std::function<std::uint32_t()>& effect) {
    settle();
    if (has("M-40")) {
        settle_with_arrivals();
    }
    if (restarted_) {
        throw Restarted{};
    }
    if (scheduler_ != nullptr) {
        scheduler_->before(access, *stimulus_);
    }
    if (restarted_) {
        throw Restarted{};
    }
    if (!has("completion behind the access")) {
        // What before() has made due comes ahead of the access (BEH-01).
        settle();
    }
    const std::uint32_t value = effect();
    if (scheduler_ != nullptr) {
        scheduler_->after({.address = access.address, .value = value, .write = access.write},
                          *stimulus_);
    }
    settle_with_arrivals();
    pass_time_until(now_ns_ + spec::kAccessNs);
    if (restarted_) {
        throw Restarted{};
    }
}

std::uint32_t Card::read(std::uint32_t address) {
    std::uint32_t result = 0;
    access({.address = address, .value = 0, .write = false}, [&] {
        reset_unseen_ = reset_unseen_ && address != spec::reg(REG_HOST_STATE);
        const auto value = value_of(address);
        result = value.value_or(0);
        record(Observed::read, address, result);
        if (!value) {
            record(Observed::fault, address, 0);
        }
        return result;
    });
    return result;
}

void Card::write(std::uint32_t address, std::uint32_t value) {
    access({.address = address, .value = value, .write = true}, [&] {
        record(Observed::write, address, value);
        if (!store(address, value)) {
            record(Observed::fault, address, 0);
        }
        return value;
    });
}

std::optional<std::uint32_t> Card::queue_value(std::uint32_t offset) const {
    const std::uint32_t queue = offset / REG_QUEUE_STRIDE;
    return offset % REG_QUEUE_STRIDE == REG_Q_HOST
               ? std::optional{enabled_.at(queue)}
               : engine_.register_value(queue, offset % REG_QUEUE_STRIDE);
}

std::optional<std::uint32_t> Card::value_of(std::uint32_t address) const {
    if (address >= RETAINED_BASE && address - RETAINED_BASE < RETAINED_SIZE) {
        return retained_[(address - RETAINED_BASE) / kWord];
    }
    if (address >= COMMAND_BASE && address - COMMAND_BASE < COMMAND_SIZE) {
        std::uint32_t word = 0;
        for (std::uint32_t i = 0; i < kWord; ++i) {
            const std::size_t place = address - COMMAND_BASE + i;
            // Not defined behind the command.
            word |= (place < command_.size() ? std::uint32_t{command_[place]} : 0xEEU) << (8 * i);
        }
        return word;
    }
    if (address >= SETTINGS_BASE && address - SETTINGS_BASE < 0x1000) {
        const std::uint32_t offset = address - SETTINGS_BASE;
        if (!std::ranges::contains(nic::checks::settings_offsets(numbers_), offset)) {
            return std::nullopt;
        }
        return banks_.at(open_ ? 1 - active_ : active_)[offset / kWord];
    }
    const std::uint32_t offset = address - REGISTER_BASE;
    if (offset >= REG_QUEUE_BASE &&
        offset < REG_QUEUE_BASE + (numbers_.queues() * REG_QUEUE_STRIDE)) {
        return queue_value(offset - REG_QUEUE_BASE);
    }
    if (offset >= spec::kCounters &&
        offset < spec::kCounters + (kWord * nic::reference::kCounters)) {
        return engine_.counter((offset - spec::kCounters) / kWord);
    }
    switch (offset) {
        case REG_HW_ID:
            return identity_;
        case REG_HW_CAPS:
            return capabilities_;
        case REG_START_CAUSE:
            return cause_;
        case REG_BOOT_COUNT:
            return starts_;
        case REG_TIME_US:
            return first_time_us_ + static_cast<std::uint32_t>(now_ns_ / spec::kNsPerUs);
        case REG_TIME_S:
            return static_cast<std::uint32_t>(now_ns_ / spec::kNsPerSecond);
        case REG_TIMER_CMP:
            return compare_;
        case REG_TIMER_ON:
            return timer_ns_ == kNever ? 0 : 1;
        case REG_FW_STATE:
            return state_;
        case REG_EV_PENDING:
            return events();
        case REG_QUEUE_PENDING:
            return queues_;
        case REG_ERR_STICKY:
            return misuse_;
        case REG_HOST_STATE:
            return host_state_;
        case REG_FEAT_OFFER_LOW:
            return offered_[0];
        case REG_FEAT_OFFER_HIGH:
            return offered_[1];
        case REG_FEAT_DRIVER_LOW:
            return static_cast<std::uint32_t>(features_);
        case REG_FEAT_DRIVER_HIGH:
            return static_cast<std::uint32_t>(features_ >> 32U);
        case REG_LINK_STATE:
            return link_;
        case REG_LINK_RATE:
            return rate_;
        case REG_HOST_STATUS:
            return status_;
        case REG_CC_STATE:
            return slot_;
        case REG_CC_SEQ:
            return command_number_;
        case REG_MB_STATE:
            return mailbox_;
        case REG_EVT_HEAD:
            return event_head_;
        case REG_TBL_GEN:
            return generation_;
        case REG_TBL_OLDEST:
            return oldest();
        default:
            return std::nullopt;
    }
}

bool Card::store_settings(std::uint32_t offset, std::uint32_t value) {
    if (!std::ranges::contains(nic::checks::settings_offsets(numbers_), offset)) {
        return false;
    }
    if (open_) {
        banks_.at(1 - active_)[offset / kWord] = value & ~reserved_bits(offset);
    } else {
        misuse(1);
    }
    return true;
}

bool Card::store_queue(std::uint32_t offset, std::uint32_t value) {
    const std::uint32_t queue = offset / REG_QUEUE_STRIDE;
    switch (offset % REG_QUEUE_STRIDE) {
        case REG_Q_CMD:
            command_queue(queue, value);
            return true;
        case REG_Q_RATE:
            engine_.set_rate(queue, value);
            return true;
        case REG_Q_BURST:
            engine_.set_burst(queue, value);
            return true;
        case REG_Q_THROTTLED:
            if ((value & 1U) != 0) {
                engine_.clear_throttled(queue);
            }
            return true;
        default:
            return false;
    }
}

/// START is the only command of part 1.
bool Card::is_legal(std::uint32_t queue, std::uint32_t command) const {
    const std::uint32_t state = engine_.register_value(queue, REG_Q_STATE).value_or(0);
    const bool may_run = enabled_.at(queue) == 1 && (host_state_ & spec::kDriverOk) != 0;
    if (habits_.part < (command == spec::kStartQueue ? 1U : 2U)) {
        return false;
    }
    switch (command) {
        case spec::kStartQueue:
            return state == spec::kDisabled && may_run;
        case spec::kStopQueue:
            return state == spec::kRun || state == spec::kError ||
                   (has("M-38") && state == spec::kHalted);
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

/// The caller works out why an illegal command came.
void Card::command_queue(std::uint32_t queue, std::uint32_t value) {
    if (is_legal(queue, value)) {
        set_bit(EVENT_QUEUE, queue);
        switch (value) {
            case spec::kStopQueue:
                engine_.stop(queue);
                break;
            case spec::kAbortQueue:
                if (queue == numbers_.queues() - 1 && slot_ != 0) {
                    slot_ = 0;
                    set_bit(EVENT_CTRL);
                }
                engine_.abort(queue);
                break;
            case spec::kReleaseQueue:
                engine_.release(queue);
                break;
            case spec::kForceQueue:
                engine_.force(queue);
                break;
            default:
                engine_.run(queue, value == spec::kResumeQueue);
                break;
        }
        return;
    }
    if (habits_.part >= 1) {
        constexpr std::uint32_t kReset = 11;
        constexpr std::uint32_t kChanged = 13;
        record(Observed::refused, spec::queue_reg(queue, REG_Q_CMD),
               reset_unseen_ ? kReset : kChanged);
    }
    if (habits_.part >= 1 || value != 0) {
        misuse(0);
    }
}

/// QUE-05.
void Card::complete_reset() {
    if (!reset_requested() || (!engine_.all_disabled() && !has("M-30"))) {
        misuse(2);
        return;
    }
    host_state_ = 0;
    set_bit(EVENT_HOST);
}

bool Card::store(std::uint32_t address, std::uint32_t value) {
    if (address >= RETAINED_BASE && address - RETAINED_BASE < RETAINED_SIZE) {
        retained_[(address - RETAINED_BASE) / kWord] = value;
        return true;
    }
    if (address >= SETTINGS_BASE && address - SETTINGS_BASE < 0x1000) {
        return store_settings(address - SETTINGS_BASE, value);
    }
    const std::uint32_t offset = address - REGISTER_BASE;
    if (offset >= REG_QUEUE_BASE &&
        offset < REG_QUEUE_BASE + (numbers_.queues() * REG_QUEUE_STRIDE)) {
        return store_queue(offset - REG_QUEUE_BASE, value);
    }
    switch (offset) {
        case REG_SW_RESTART:
            if (value == spec::kRestartKey) {
                restart_cpu(2);
            }
            return true;
        case REG_PANIC:
            restart_cpu(3);
            return true;
        case REG_TIMER_CMP:
            compare_ = value;
            if (timer_ns_ != kNever) {
                arm();
            }
            return true;
        case REG_TIMER_ON:
            timer_ns_ = kNever;
            if ((value & 1U) != 0) {
                arm();
            }
            return true;
        case REG_WDOG_FEED:
            watchdog_ns_ = now_ns_ + spec::kWatchdogNs;
            return true;
        case REG_FW_STATE:
            state_ = value <= 2 ? value : state_;
            return true;
        case REG_EV_PENDING:
            events_ &= ~value;
            return true;
        case REG_QUEUE_PENDING:
            queues_ &= ~value;
            return true;
        case REG_ERR_STICKY:
            clear_misuse(value);
            return true;
        case REG_FEAT_OFFER_LOW:
            offered_[0] = value;
            return true;
        case REG_FEAT_OFFER_HIGH:
            offered_[1] = value;
            return true;
        case REG_HOST_STATUS:
            if (std::exchange(status_, value & 1U) == (value & 1U) || habits_.part < 2) {
                return true;
            }
            if (host_state_ == spec::kDriverOk || has("M-55")) {
                record(Observed::config_notify, 0, 0);
            } else if (reset_asked_) {
                link_owed_ = !has("two changes are none") || !link_owed_;
            }
            return true;
        case REG_CC_DONE:
            complete(value);
            return true;
        case REG_TBL_CTL:
            control_table(value);
            return true;
        case REG_EVT_HEAD:
            event_head_ = value;
            return true;
        case REG_RESET_DONE:
            if (habits_.part >= 1) {
                complete_reset();
            }
            return true;
        case REG_MB_DONE:
            return true;
        default:
            return false;
    }
}

void Card::arm() {
    const std::uint32_t now_us = first_time_us_ + static_cast<std::uint32_t>(now_ns_ / 1000);
    const bool due = now_us - compare_ < 0x80000000U;
    timer_ns_ = due ? now_ns_ : ((now_ns_ / 1000) + (compare_ - now_us)) * 1000;
    if (timer_ns_ == now_ns_) {
        apply({.time_ns = timer_ns_, .order = kTimer});
    }
}

/// A write that the hardware refuses changes nothing else.
void Card::misuse(std::uint32_t bit) {
    if (((misuse_ >> bit) & 1U) == 0) {
        misuse_ |= 1U << bit;
        set_bit(EVENT_FATAL);
    }
}

void Card::clear_misuse(std::uint32_t bits) {
    if ((misuse_ & bits) != 0) {
        misuse_ &= ~bits;
        set_bit(EVENT_FATAL);
    }
}

void Card::complete(std::uint32_t value) {
    if (slot_ == 0 || (value & 0xFFFFU) != (command_number_ & 0xFFFFU)) {
        misuse(3);
        return;
    }
    slot_ = 0;
    set_bit(EVENT_CTRL);
    engine_.complete_command(static_cast<std::uint8_t>(value >> 16U));
}

void Card::control_table(std::uint32_t value) {
    auto& shadow = banks_.at(1 - active_);
    const auto& active = banks_.at(active_);
    if (value == 1) {
        if (open_ || oldest() != generation_) {
            misuse(1);
            return;
        }
        shadow = active;
        open_ = true;
    } else if (value == 2 || value == 3) {
        if (!open_) {
            misuse(1);
            return;
        }
        if (value == 3) {
            const auto mac = nic::checks::decode(shadow, limits_of(numbers_)).settings.mac;
            shadow = encode(nic::reference::reset_settings(limits_of(numbers_), mac));
            return;
        }
        open_ = false;
        active_ = 1 - active_;
        ++generation_;
        if (oldest() != generation_) {
            set_bit(EVENT_TABLE);
        }
        engine_.settings_changed();
    }
}

/// Before part 3 the settings have no effect. The control queue has none.
nic::reference::Coalescing Card::coalescing(std::uint32_t queue) const {
    const bool one_queue_more = has("coalescing of the control queue");
    const bool coalesces =
        habits_.card_coalesces() ? !has("no coalescing") : has("coalescing before its part");
    if (!coalesces || (queue == numbers_.queues() - 1 && !one_queue_more)) {
        return {};
    }
    const std::uint32_t of = queue == numbers_.queues() - 1 ? queue - 1 : queue;
    const std::uint32_t place = SET_COALESCING + (of * SET_COALESCING_STRIDE);
    return {.packets = active_word(place + SET_MAX_PACKETS),
            .usecs = active_word(place + SET_MAX_USECS)};
}

}  // namespace rehearsal
