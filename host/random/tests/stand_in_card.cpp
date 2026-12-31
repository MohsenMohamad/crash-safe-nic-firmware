#include "host/random/tests/stand_in_card.hpp"

#include <sys/auxv.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "host/checks/bank.hpp"
#include "host/checks/limits.hpp"
#include "host/checks/spec.hpp"
#include "host/random/operation.hpp"
#include "host/random/random.hpp"
#include "host/random/tests/stand_in.hpp"
#include "host/random/tests/stand_in_queues.hpp"
#include "host/reference/classifier.hpp"
#include "host/reference/ring.hpp"
#include "host/reference/settings.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/settings.h"
#include "interface/testbench.hpp"

namespace nic::random {
namespace {

namespace spec = checks::spec;

constexpr std::uint32_t kWord = 4;
constexpr std::uint32_t kBankWords = 0x580 / kWord;
constexpr std::uint32_t kFactoryLow = 0x43494E02;
constexpr std::uint32_t kFactoryHigh = 0x00000100;
constexpr std::uint32_t kTransactionMisuse = 1U << 1U;
constexpr std::uint32_t kResetMisuse = 1U << 2U;
constexpr std::uint32_t kCompletionMisuse = 1U << 3U;

bool inside(std::uint32_t address, std::uint32_t base, std::uint32_t size) {
    return address >= base && address - base < size;
}

void put_address(std::map<std::uint32_t, std::uint32_t>& words, std::uint32_t offset,
                 const reference::Address& address) {
    const auto byte = [&](std::size_t i) { return std::uint32_t{address.at(i)}; };
    words[offset] = byte(0) | (byte(1) << 8U) | (byte(2) << 16U) | (byte(3) << 24U);
    words[offset + kWord] = byte(4) | (byte(5) << 8U);
}

template <typename Bytes>
void put_bytes(std::map<std::uint32_t, std::uint32_t>& words, std::uint32_t offset,
               const Bytes& bytes) {
    std::uint32_t place = offset;
    for (const std::uint32_t byte : bytes) {
        words[place / kWord * kWord] |= byte << (place % kWord * 8);
        ++place;
    }
}

}  // namespace

std::map<std::uint32_t, std::uint32_t> encode(const reference::Settings& settings) {
    std::map<std::uint32_t, std::uint32_t> words;
    words[SET_RX_MODE] = (settings.promiscuous ? 1U : 0U) | (settings.all_multicast ? 2U : 0U) |
                         (settings.unicast_overflow ? 4U : 0U) |
                         (settings.multicast_overflow ? 8U : 0U);
    words[SET_PAIRS] = settings.pairs;
    put_address(words, SET_MAC_LOW, settings.mac);
    const auto put_list = [&](std::uint32_t count, std::uint32_t base,
                              const std::vector<reference::Address>& entries) {
        words[count] = static_cast<std::uint32_t>(entries.size());
        for (const reference::Address& entry : entries) {
            put_address(words, base, entry);
            base += SET_FILTER_STRIDE;
        }
    };
    put_list(SET_UNICAST_COUNT, SET_UNICAST, settings.unicast);
    put_list(SET_MULTICAST_COUNT, SET_MULTICAST, settings.multicast);
    for (std::uint32_t offset = SET_VLAN; offset < SET_UNICAST; offset += kWord) {
        words[offset] = 0;
    }
    for (const std::uint32_t vlan : settings.vlans) {
        words[SET_VLAN + (vlan / 32 * kWord)] |= 1U << (vlan % 32);
    }
    for (const auto& [queue, values] : settings.coalescing) {
        const std::uint32_t place = SET_COALESCING + (queue * SET_COALESCING_STRIDE);
        words[place + SET_MAX_PACKETS] = values.packets;
        words[place + SET_MAX_USECS] = values.usecs;
    }
    words[SET_RSS] = 0;
    if (const auto& rss = settings.rss) {
        words[SET_RSS] = 1U | (static_cast<std::uint32_t>(rss->table.size() - 1) << 8U) |
                         (rss->unclassified << 16U);
        words[SET_HASH_TYPES] = 0;
        for (const reference::HashType type : rss->types) {
            words[SET_HASH_TYPES] |= 1U << std::to_underlying(type);
        }
        put_bytes(words, SET_RSS_KEY, rss->key);
        put_bytes(words, SET_RSS_TABLE, rss->table);
    }
    return words;
}

StandInCard::StandInCard(Profile profile, const PowerOn& options, Observer& observer,
                         Scheduler& scheduler, Flaw flaw, Scope scope)
    : numbers_{spec::numbers(profile)},
      limits_{
          .pairs = numbers_.pairs, .unicast = numbers_.unicast, .multicast = numbers_.multicast},
      observer_{&observer},
      scheduler_{&scheduler},
      flaw_{flaw},
      scope_{scope},
      first_time_us_{options.time_us},
      active_(kBankWords),
      shadow_(kBankWords) {
    reg(REG_HW_ID) = spec::kHwId;
    reg(REG_HW_CAPS) = numbers_.pairs | (std::uint32_t{spec::kInterfaceVersion} << 8U) |
                       (numbers_.unicast << 16U) | (numbers_.multicast << 24U);
    reg(REG_BOOT_COUNT) = 1;
    reg(REG_LINK_STATE) = 1;
    reg(REG_LINK_RATE) = numbers_.link_rate_kbit;
    reg(REG_CC_SEQ) = options.cc_seq;
    reg(REG_TBL_GEN) = options.tbl_gen;
    reg(REG_TBL_OLDEST) = options.tbl_gen;
    active_[SET_PAIRS / kWord] = 1;
    active_[SET_MAC_LOW / kWord] = kFactoryLow;
    active_[SET_MAC_HIGH / kWord] = kFactoryHigh;
    settings_ = checks::decode(active_, limits_).settings;
    // AT_RANDOM is an address on the first stack. A child by fork has the same one.
    Random random{options.retained_seed + (flaw == Flaw::address ? ::getauxval(AT_RANDOM) : 0)};
    for (std::uint32_t i = 0; i < RETAINED_SIZE / kWord; ++i) {
        retained_.push_back(random.word());
    }
    if (scope >= Scope::queues) {
        chains_ = std::make_unique<StandInQueues>(numbers_, options, flaw,
                                                  static_cast<Surroundings&>(*this));
    }
    events_ = spec::kEventsAfterStart & spec::kClearableEvents;
    queues_ = numbers_.queue_mask();
    record(Observed::cpu_start, 0, spec::kCausePowerOn);
}

std::uint32_t& StandInCard::reg(std::uint32_t offset) { return registers_[offset]; }

std::uint32_t StandInCard::reg(std::uint32_t offset) const {
    const auto found = registers_.find(offset);
    return found == registers_.end() ? 0 : found->second;
}

void StandInCard::record(const Observation& entry) {
    Observation stamped = entry;
    stamped.number = entries_++;
    stamped.time_ns = now_ns_;
    observer_->observe(stamped);
}

void StandInCard::record(Observed kind, std::uint32_t address, std::uint32_t value) {
    record({.address = address, .value = value, .kind = kind});
}

void StandInCard::level(std::uint32_t offset, std::uint32_t value) {
    reg(offset) = value;
    record(Observed::level, spec::reg(offset), value);
}

/// A level has changed (DEV-04), unless the change is lost.
void StandInCard::change(std::uint32_t event) {
    const bool lost = (losses_ & spec::bit(event)) != 0;
    losses_ &= ~spec::bit(event);
    events_ |= lost ? 0 : spec::bit(event);
    record(lost ? Observed::lost : Observed::pending, spec::reg(REG_EV_PENDING), spec::bit(event));
}

void StandInCard::change_queue(std::uint32_t queue) {
    const bool lost = (losses_ & spec::bit(EVENT_QUEUE)) != 0;
    losses_ &= ~spec::bit(EVENT_QUEUE);
    queues_ |= lost ? 0 : 1U << queue;
    record(lost ? Observed::lost : Observed::pending, spec::reg(REG_QUEUE_PENDING), 1U << queue);
}

std::optional<StandInCard::Due> StandInCard::next_due() const {
    std::optional<Due> next;
    const auto offer = [&](const Due& due) { next = next ? std::min(*next, due) : due; };
    if (timer_ns_) {
        offer({.time_ns = *timer_ns_, .kind = DueKind::timer, .frame = 0});
    }
    if (const auto queue = chains_ ? chains_->next_due() : std::nullopt) {
        constexpr std::array kKinds = {DueKind::queue_end, DueKind::queue_look,
                                       DueKind::queue_coalescing, DueKind::queue_limiter};
        offer({.time_ns = queue->time_ns,
               .kind = kKinds.at(std::to_underlying(queue->group)),
               .frame = 0});
    }
    for (const Frame& frame : frames_) {
        if (frame.in_chain) {
            continue;
        }
        offer(frame.began
                  ? Due{.time_ns = frame.end_ns, .kind = DueKind::end, .frame = frame.number}
                  : Due{.time_ns = frame.arrival_ns,
                        .kind = DueKind::arrival,
                        .frame = frame.number});
    }
    return next;
}

void StandInCard::apply(const Due& due) {
    now_ns_ = std::max(now_ns_, due.time_ns);
    if (due.kind == DueKind::timer) {
        timer_ns_.reset();
        level(REG_TIMER_ON, 0);
        change(EVENT_TIMER);
        return;
    }
    using Group = StandInQueues::Group;
    constexpr std::array<std::pair<DueKind, Group>, 4> kGroups = {
        {{DueKind::queue_end, Group::completion},
         {DueKind::queue_look, Group::look},
         {DueKind::queue_coalescing, Group::coalescing},
         {DueKind::queue_limiter, Group::limiter}}};
    for (const auto& [kind, group] : kGroups) {
        if (due.kind == kind) {
            chains_->apply(group);
            return;
        }
    }
    const auto frame = std::ranges::find(frames_, due.frame, &Frame::number);
    const auto number = static_cast<std::uint32_t>(frame->number);
    if (due.kind == DueKind::end) {
        const std::uint32_t outcome = frame->outcome;
        if (chains_ && outcome < DROP_BASE) {
            frame->in_chain = true;
            record(Observed::classify_end, number, outcome);
            const ByteString bytes = std::exchange(frame->bytes, {});
            chains_->receive(2 * outcome, number, bytes);
            return;
        }
        if (chains_) {
            chains_->count(outcome - DROP_BASE);
        }
        frames_.erase(frame);
        record(Observed::classify_end, number, outcome);
        update_oldest();
        return;
    }
    frame->began = true;
    frame->generation = reg(REG_TBL_GEN);
    if (chains_) {
        chains_->count(std::to_underlying(reference::Counter::rx_received));
    }
    const auto outcome =
        reference::classify(frame->bytes,
                            {.link_up = reg(REG_LINK_STATE) == 1,
                             .vlan_filter = (reg(REG_FEAT_DRIVER_LOW) & (1U << 19U)) != 0},
                            settings_);
    frame->outcome = outcome.drop ? DROP_BASE + std::to_underlying(*outcome.drop) : outcome.pair;
    record(Observed::classify_begin, number, frame->generation);
}

void StandInCard::end_frame(std::uint32_t frame, std::uint32_t outcome) {
    record(Observed::frame_end, frame, outcome);
    std::erase_if(frames_, [&](const Frame& each) { return each.number == frame; });
    update_oldest();
}

/// Applies what is due up to this time. Frames that arrive exactly then come behind the
/// access of the firmware.
void StandInCard::settle(std::uint64_t time_ns, bool with_arrivals) {
    for (auto due = next_due(); due; due = next_due()) {
        if (due->time_ns > time_ns ||
            (due->time_ns == time_ns && due->kind == DueKind::arrival && !with_arrivals)) {
            return;
        }
        apply(*due);
    }
}

/// The 100 ns of an access. What is due exactly at their end is not applied yet.
void StandInCard::pass_time() {
    const std::uint64_t end_ns = now_ns_ + spec::kAccessNs;
    settle(end_ns - 1, true);
    now_ns_ = end_ns;
}

bool StandInCard::wait(std::optional<std::uint64_t> time_ns) {
    while (events_ == 0 && queues_ == 0) {
        const auto due = next_due();
        if (time_ns && (!due || due->time_ns >= *time_ns)) {
            now_ns_ = std::max(now_ns_, *time_ns);
            return false;
        }
        if (!due) {
            std::abort();
        }
        apply(*due);
    }
    return true;
}

std::uint32_t StandInCard::read(std::uint32_t address) {
    settle(now_ns_, false);
    scheduler_->before({.address = address, .value = 0, .write = false}, *this);
    settle(now_ns_, false);
    const std::uint32_t value = load(address);
    record(Observed::read, address, value);
    if (address == spec::reg(REG_HOST_STATE)) {
        shown_host_ = value;
        reset_since_shown_ = false;
    } else if (const auto queue = spec::queue_register(address, numbers_.queues())) {
        if (queue->offset == REG_Q_STATE) {
            shown_[queue->queue].state = value;
        } else if (queue->offset == REG_Q_HOST) {
            shown_[queue->queue].enabled = value != 0;
        }
    }
    scheduler_->after({.address = address, .value = value, .write = false}, *this);
    settle(now_ns_, true);
    pass_time();
    return value;
}

void StandInCard::write(std::uint32_t address, std::uint32_t value) {
    const Access access{.address = address, .value = value, .write = true};
    settle(now_ns_, false);
    scheduler_->before(access, *this);
    settle(now_ns_, false);
    record(Observed::write, address, value);
    store(address, value);
    scheduler_->after(access, *this);
    settle(now_ns_, true);
    pass_time();
}

std::uint32_t StandInCard::load(std::uint32_t address) const {
    if (inside(address, SETTINGS_BASE, kBankWords * kWord)) {
        return (open_ ? shadow_ : active_).at((address - SETTINGS_BASE) / kWord);
    }
    if (inside(address, RETAINED_BASE, RETAINED_SIZE)) {
        return retained_.at((address - RETAINED_BASE) / kWord);
    }
    if (inside(address, COMMAND_BASE, COMMAND_SIZE)) {
        std::uint32_t value = 0;
        for (std::uint32_t i = kWord; i > 0; --i) {
            const std::uint32_t place = address - COMMAND_BASE + i - 1;
            value = (value << 8U) | (place < command_.size() ? command_[place] : 0xEEU);
        }
        return value;
    }
    if (const auto queue = spec::queue_register(address, numbers_.queues()); chains_ && queue) {
        return chains_->load(queue->queue, queue->offset);
    }
    if (chains_ && inside(address, spec::reg(spec::kCounters), reference::kCounters * kWord)) {
        return chains_->counter((address - spec::reg(spec::kCounters)) / kWord);
    }
    switch (address) {
        case spec::reg(REG_TIME_US):
            return first_time_us_ + static_cast<std::uint32_t>(now_ns_ / spec::kNsPerUs);
        case spec::reg(REG_EV_PENDING):
            return events_ | (queues_ != 0 ? spec::bit(EVENT_QUEUE) : 0);
        case spec::reg(REG_QUEUE_PENDING):
            return queues_;
        default:
            return reg(address - REGISTER_BASE);
    }
}

void StandInCard::store(std::uint32_t address, std::uint32_t value) {
    if (inside(address, SETTINGS_BASE, kBankWords * kWord)) {
        if (open_) {
            shadow_.at((address - SETTINGS_BASE) / kWord) = value;
        } else {
            misuse(kTransactionMisuse);
        }
    } else if (inside(address, RETAINED_BASE, RETAINED_SIZE)) {
        retained_.at((address - RETAINED_BASE) / kWord) = value;
    } else if (const auto queue = spec::queue_register(address, numbers_.queues());
               chains_ && queue) {
        if (queue->offset == REG_Q_CMD) {
            command_queue(queue->queue, value);
        } else {
            chains_->store(queue->queue, queue->offset, value);
        }
    } else {
        store_register(address - REGISTER_BASE, value);
    }
}

void StandInCard::store_register(std::uint32_t offset, std::uint32_t value) {
    switch (offset) {
        case REG_EV_PENDING:
            events_ &= ~value;
            if (flaw_ == Flaw::endless_event && value == spec::bit(EVENT_LINK)) {
                raise_event(EVENT_LINK);
            }
            break;
        case REG_QUEUE_PENDING:
            queues_ &= ~value;
            break;
        case REG_ERR_STICKY:
            if ((reg(offset) & value) != 0) {
                reg(offset) &= ~value;
                change(EVENT_FATAL);
            }
            break;
        case REG_TIMER_ON:
            reg(offset) = value & 1U;
            arm();
            break;
        case REG_TIMER_CMP:
            reg(offset) = value;
            arm();
            break;
        case REG_CC_DONE:
            complete(value);
            break;
        case REG_RESET_DONE:
            finish_reset();
            break;
        case REG_HOST_STATUS:
            show_status(value);
            break;
        case REG_TBL_CTL:
            control_table(value);
            break;
        default:
            reg(offset) = value;
            break;
    }
}

void StandInCard::arm() {
    timer_ns_.reset();
    if (reg(REG_TIMER_ON) == 0) {
        return;
    }
    const std::uint32_t now_us = load(spec::reg(REG_TIME_US));
    const std::uint32_t compare = reg(REG_TIMER_CMP);
    if (spec::reached(now_us, compare)) {
        apply({.time_ns = now_ns_, .kind = DueKind::timer, .frame = 0});
        return;
    }
    timer_ns_ = ((now_ns_ / spec::kNsPerUs) + (compare - now_us)) * spec::kNsPerUs;
}

void StandInCard::complete(std::uint32_t value) {
    if ((reg(REG_CC_STATE) & 1U) == 0 || (value & 0xFFFFU) != (reg(REG_CC_SEQ) & 0xFFFFU)) {
        misuse(kCompletionMisuse);
        return;
    }
    reg(REG_CC_STATE) = 0;
    change(EVENT_CTRL);
    if (chains_) {
        chains_->complete_command(value >> 16U);
    }
}

void StandInCard::empty_slot() {
    if (std::exchange(reg(REG_CC_STATE), 0) != 0) {
        change(EVENT_CTRL);
    }
}

void StandInCard::command_queue(std::uint32_t queue, std::uint32_t value) {
    if (chains_->store(queue, REG_Q_CMD, value)) {
        return;
    }
    const Shown& shown = shown_[queue];
    std::uint32_t race = 0;
    if (StandInQueues::is_legal(value, shown.state, shown.enabled,
                                shown_host_ == spec::kDriverOk)) {
        race = reset_since_shown_ ? 11 : 13;
    }
    record(Observed::refused, spec::queue_reg(queue, REG_Q_CMD), race);
    misuse(1);
}

void StandInCard::finish_reset() {
    if (!reset_requested() || !chains_->all_disabled()) {
        misuse(kResetMisuse);
        return;
    }
    reg(REG_HOST_STATE) = 0;
    change(EVENT_HOST);
}

/// HIF-04
void StandInCard::show_status(std::uint32_t value) {
    const bool changed = ((std::exchange(reg(REG_HOST_STATUS), value) ^ value) & 1U) != 0;
    if (!chains_ || !changed) {
        return;
    }
    if (driver_ok()) {
        record(Observed::config_notify, 0, 0);
    } else {
        status_owed_ = reset_heard_;
    }
}

void StandInCard::control_table(std::uint32_t value) {
    constexpr std::uint32_t kBegin = 1;
    constexpr std::uint32_t kCommit = 2;
    constexpr std::uint32_t kDefaults = 3;
    if (value == kBegin) {
        if (open_ || !table_is_idle()) {
            misuse(kTransactionMisuse);
            return;
        }
        shadow_ = active_;
        open_ = true;
    } else if (value == kDefaults) {
        if (!open_) {
            misuse(kTransactionMisuse);
            return;
        }
        const std::uint32_t low = shadow_[SET_MAC_LOW / kWord];
        const std::uint32_t high = shadow_[SET_MAC_HIGH / kWord];
        std::ranges::fill(shadow_, 0);
        shadow_[SET_PAIRS / kWord] = 1;
        shadow_[SET_MAC_LOW / kWord] = low;
        shadow_[SET_MAC_HIGH / kWord] = high;
    } else if (value == kCommit) {
        if (!open_) {
            misuse(kTransactionMisuse);
            return;
        }
        const bool was_idle = table_is_idle();
        active_ = shadow_;
        open_ = false;
        settings_ = checks::decode(active_, limits_).settings;
        if (chains_) {
            chains_->change_settings();
        }
        ++reg(REG_TBL_GEN);
        reg(REG_TBL_OLDEST) = oldest();
        if (table_is_idle() != was_idle) {
            change(EVENT_TABLE);
        }
    }
}

void StandInCard::misuse(std::uint32_t bit) {
    if ((reg(REG_ERR_STICKY) & bit) == 0) {
        reg(REG_ERR_STICKY) |= bit;
        change(EVENT_FATAL);
    }
}

std::uint32_t StandInCard::oldest() const {
    const std::uint32_t generation = reg(REG_TBL_GEN);
    std::uint32_t age = 0;
    for (const Frame& frame : frames_) {
        age = frame.began ? std::max(age, generation - frame.generation) : age;
    }
    return generation - age - (holds_ ? 1 : 0);
}

void StandInCard::update_oldest() {
    const std::uint32_t value = oldest();
    if (value == reg(REG_TBL_OLDEST)) {
        return;
    }
    const bool was_idle = table_is_idle();
    level(REG_TBL_OLDEST, value);
    if (table_is_idle() != was_idle) {
        change(EVENT_TABLE);
    }
}

void StandInCard::set_link(bool up, std::uint32_t rate_kbit) {
    bool changed = false;
    const auto set = [&](std::uint32_t offset, std::uint32_t value) {
        if (reg(offset) != value) {
            level(offset, value);
            changed = true;
        }
    };
    set(REG_LINK_STATE, up ? 1 : 0);
    if (up) {
        set(REG_LINK_RATE, rate_kbit);
    }
    if (changed) {
        change(EVENT_LINK);
    }
}

void StandInCard::set_driver_ok(std::uint64_t negotiated_features) {
    level(REG_FEAT_DRIVER_LOW, static_cast<std::uint32_t>(negotiated_features));
    level(REG_FEAT_DRIVER_HIGH, static_cast<std::uint32_t>(negotiated_features >> 32U));
    level(REG_HOST_STATE, 2);
    change(EVENT_HOST);
    if (std::exchange(status_owed_, false) && flaw_ != Flaw::silent_link) {
        record(Observed::config_notify, 0, 0);
    }
}

void StandInCard::post_command(std::span<const std::uint8_t> bytes) {
    if (flaw_ == Flaw::gap_in_record && bytes[0] == 1 && bytes[1] == 1) {
        ++entries_;
    }
    command_.assign(bytes.begin(), bytes.end());
    const auto size = static_cast<std::uint32_t>(
        std::min<std::size_t>(bytes.size(), checks::kCommandBytes.largest));
    level(REG_CC_STATE, checks::full_slot(size) | (bytes.size() > size ? 2U : 0U));
    level(REG_CC_SEQ, reg(REG_CC_SEQ) + 1);
    change(EVENT_CTRL);
}

std::uint64_t StandInCard::receive(std::span<const std::uint8_t> bytes, std::uint64_t arrival_ns,
                                   std::uint64_t classify_ns) {
    frames_.push_back({.number = next_frame_,
                       .bytes = {bytes.begin(), bytes.end()},
                       .arrival_ns = arrival_ns,
                       .end_ns = arrival_ns + classify_ns});
    return next_frame_++;
}

void StandInCard::read_config() {
    const checks::BankWords& bank = flaw_ == Flaw::shown_shadow && open_ ? shadow_ : active_;
    record(Observed::config_read, 0, bank.at(SET_MAC_LOW / kWord));
    record(Observed::config_read, 4, bank.at(SET_MAC_HIGH / kWord) | (reg(REG_HOST_STATUS) << 16U));
    record(Observed::config_read, 8, numbers_.pairs);
    // Speed and duplex unknown, 40 bytes of key, 128 table entries, six hash types.
    record(Observed::config_read, 12, 0xFFFFFFFF);
    record(Observed::config_read, 16, 0x008028FF);
    record(Observed::config_read, 20, 0x0000003F);
}

std::uint32_t StandInCard::active_word(std::uint32_t offset) const {
    return active_.at(offset / kWord);
}

void StandInCard::hold_old_generation(bool on) {
    holds_ = on;
    update_oldest();
}

void StandInCard::raise_event(std::uint32_t event) {
    events_ |= spec::bit(event);
    record(Observed::pending, spec::reg(REG_EV_PENDING), spec::bit(event));
}

void StandInCard::raise_queue(std::uint32_t queue) {
    queues_ |= 1U << queue;
    record(Observed::pending, spec::reg(REG_QUEUE_PENDING), 1U << queue);
}

void StandInCard::lose_next(std::uint32_t event) { losses_ |= spec::bit(event); }

void StandInCard::set_host_enable(std::uint32_t queue, bool enabled) {
    chains_->set_host_enable(queue, enabled);
}

void StandInCard::request_reset() {
    chains_->hear_reset();
    level(REG_HOST_STATE, spec::kResetRequest);
    change(EVENT_HOST);
    reset_since_shown_ = true;
    reset_heard_ = true;
    status_owed_ = false;
}

void StandInCard::set_memory(std::span<const GuestRegion> regions) { chains_->set_memory(regions); }

void StandInCard::set_ring(std::uint32_t queue, const RingSetup& ring) {
    chains_->set_ring(queue, ring);
}

void StandInCard::ring_doorbell(std::uint32_t queue) { chains_->ring_doorbell(queue); }

std::uint16_t StandInCard::next_fetch(std::uint32_t queue) const {
    return chains_->next_fetch(queue);
}

void StandInCard::finish_dma(std::uint64_t chain, DmaStep step) {
    chains_->finish_dma(chain, step);
}

void StandInCard::expire_coalescing(std::uint32_t queue) { chains_->expire_coalescing(queue); }

reference::Coalescing StandInCard::coalescing(std::uint32_t queue) const {
    if (scope_ < Scope::coalescing || queue >= 2 * numbers_.pairs) {
        return {};
    }
    const std::uint32_t place = SET_COALESCING + (queue * SET_COALESCING_STRIDE);
    return {.packets = active_.at((place + SET_MAX_PACKETS) / kWord),
            .usecs = active_.at((place + SET_MAX_USECS) / kWord)};
}

std::uint32_t StandInCard::peek(std::uint32_t offset) const { return load(spec::reg(offset)); }

void StandInCard::post_request(std::span<const std::uint8_t> /*bytes*/) { std::abort(); }
void StandInCard::set_misuse(std::uint32_t /*bits*/) { std::abort(); }
void StandInCard::restart_cpu(std::uint32_t /*cause*/) { std::abort(); }

}  // namespace nic::random
