#include "generator.hpp"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "host/checks/spec.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "script.hpp"

namespace script {

namespace spec = nic::checks::spec;
using nic::Observed;

namespace {

constexpr std::uint32_t kSoftwareAll = 0xFF;

template <typename T>
T pick(std::mt19937_64& random, const std::vector<T>& choices) {
    return choices.at(random() % choices.size());
}

}  // namespace

std::string describe(const Style& style) {
    return std::format(
        "seed {}: time {} pending {} shuffled {} extra {} status {} magic {} queue bit {} "
        "pending first {} no empty waits {} early deadlines {}",
        style.seed, std::to_underlying(style.time_read), std::to_underlying(style.pending_read),
        style.shuffled_reads, style.extra_reads, style.rewrites_status, style.rewrites_magic,
        style.writes_queue_bit, style.pending_before_level, style.no_empty_waits,
        style.early_deadlines);
}

Style style_of(std::uint64_t seed) {
    std::mt19937_64 random{seed};
    const auto coin = [&] { return (random() & 1U) != 0; };
    using Pending = Style::PendingRead;
    using Time = Style::TimeRead;
    return {.time_read = pick<Time>(random, {Time::first, Time::after_events, Time::last}),
            .pending_read = pick<Pending>(random, {Pending::once_at_the_end, Pending::after_each,
                                                   Pending::only_if_different}),
            .shuffled_reads = coin(),
            .extra_reads = coin(),
            .rewrites_status = coin(),
            .rewrites_magic = coin(),
            .writes_queue_bit = coin(),
            .pending_before_level = coin(),
            .no_empty_waits = coin(),
            .early_deadlines = coin(),
            .seed = seed};
}

Generator::Generator(Style style, std::uint32_t first_time_us, nic::Profile profile)
    : style_{style}, numbers_{spec::numbers(profile)}, record_{first_time_us}, random_{style.seed} {
    levels_.rate = numbers_.link_rate_kbit;
}

// The device side: values, bits and time.

std::uint32_t Generator::events() const { return events_ | (queues_ != 0 ? 4U : 0U); }

std::uint32_t Generator::value_of(std::uint32_t address) const {
    if (address >= spec::queue_reg(0, 0) && address < spec::queue_reg(numbers_.queues(), 0)) {
        const std::uint32_t queue = (address - spec::queue_reg(0, 0)) / REG_QUEUE_STRIDE;
        return address == spec::queue_reg(queue, REG_Q_HOST) ? levels_.queue_host.at(queue) : 0;
    }
    switch (address) {
        case spec::reg(REG_HW_ID):
            return 0x4E494331;
        case spec::reg(REG_HW_CAPS):
            return numbers_.pairs == 4 ? 0x20100104 : 0x02020102;
        case spec::reg(REG_START_CAUSE):
            return cause_;
        case spec::reg(REG_BOOT_COUNT):
            return starts_;
        case spec::reg(REG_TIME_US):
            return record_.now_us();
        case spec::reg(REG_FW_STATE):
            return state_;
        case spec::reg(REG_EV_PENDING):
            return events();
        case spec::reg(REG_QUEUE_PENDING):
            return queues_;
        case spec::reg(REG_ERR_STICKY):
            return levels_.misuse;
        case spec::reg(REG_HOST_STATE):
            return levels_.host;
        case spec::reg(REG_FEAT_OFFER_LOW):
            return features_[0];
        case spec::reg(REG_FEAT_OFFER_HIGH):
            return features_[1];
        case spec::reg(REG_LINK_STATE):
            return levels_.link;
        case spec::reg(REG_LINK_RATE):
            return levels_.rate;
        case spec::reg(REG_HOST_STATUS):
            return status_;
        case spec::reg(REG_CC_STATE):
            return levels_.command;
        case spec::reg(REG_CC_SEQ):
            return levels_.command_number;
        case spec::reg(REG_MB_STATE):
            return levels_.mailbox;
        case spec::reg(REG_TBL_OLDEST):
            return levels_.oldest;
        case spec::kTraceMagicAddress:
            return magic_;
        case spec::kTraceCountAddress:
            return trace_count_;
        default:
            return 0;
    }
}

void Generator::apply(std::uint32_t address, std::uint32_t value) {
    switch (address) {
        case spec::reg(REG_EV_PENDING):
            events_ &= ~value;
            break;
        case spec::reg(REG_QUEUE_PENDING):
            queues_ &= ~value;
            break;
        case spec::reg(REG_ERR_STICKY):
            levels_.misuse &= ~value;
            break;
        case spec::reg(REG_FEAT_OFFER_LOW):
            features_[0] = value;
            break;
        case spec::reg(REG_FEAT_OFFER_HIGH):
            features_[1] = value;
            break;
        case spec::reg(REG_FW_STATE):
            state_ = value;
            break;
        case spec::reg(REG_HOST_STATUS):
            status_ = value;
            break;
        case spec::kTraceMagicAddress:
            magic_ = value;
            break;
        case spec::kTraceCountAddress:
            trace_count_ = value;
            break;
        default:
            break;
    }
}

void Generator::set_bit(std::uint32_t event, std::optional<std::uint32_t> queue) {
    const std::uint32_t bit = 1U << event;
    const std::uint32_t address = spec::reg(queue ? REG_QUEUE_PENDING : REG_EV_PENDING);
    const std::uint32_t value = queue ? 1U << *queue : bit;
    if ((lose_ & bit) != 0) {
        lose_ &= ~bit;
        record_.add(Observed::lost, address, value);
        return;
    }
    record_.add(Observed::pending, address, value);
    (queue ? queues_ : events_) |= value;
}

/// The order of the entries of one change is free.
void Generator::changed(std::uint32_t event,
                        const std::vector<std::pair<std::uint32_t, std::uint32_t>>& levels,
                        std::optional<std::uint32_t> queue) {
    if (style_.pending_before_level) {
        set_bit(event, queue);
    }
    for (const auto& [address, value] : levels) {
        record_.add(Observed::level, address, value);
    }
    if (!style_.pending_before_level) {
        set_bit(event, queue);
    }
}

void Generator::raise(std::uint32_t event) {
    record_.pending(event);
    events_ |= 1U << event;
}

void Generator::raise_queue(std::uint32_t queue) {
    record_.pending_queue(queue);
    queues_ |= 1U << queue;
}

void Generator::enable(std::uint32_t queue, bool on) {
    levels_.queue_host.at(queue) = on ? 1 : 0;
    changed(EVENT_QUEUE, {{spec::queue_reg(queue, REG_Q_HOST), on ? 1U : 0U}}, queue);
}

void Generator::change_link(bool up) {
    levels_.link = up ? 1 : 0;
    changed(EVENT_LINK, {{spec::reg(REG_LINK_STATE), levels_.link}});
}

void Generator::change_rate(std::uint32_t rate_kbit) {
    levels_.rate = rate_kbit;
    changed(EVENT_LINK, {{spec::reg(REG_LINK_RATE), rate_kbit}});
}

void Generator::request_reset() {
    levels_.host = 1;
    changed(EVENT_HOST, {{spec::reg(REG_HOST_STATE), 1}});
}

void Generator::change(std::uint32_t event) {
    switch (event) {
        case EVENT_FATAL:
            levels_.misuse |= 1;
            changed(event, {{spec::reg(REG_ERR_STICKY), levels_.misuse}});
            break;
        case EVENT_HOST:
            levels_.host = 2;
            changed(event, {{spec::reg(REG_FEAT_DRIVER_LOW), spec::kFeaturesLow},
                            {spec::reg(REG_FEAT_DRIVER_HIGH), spec::kFeaturesHigh},
                            {spec::reg(REG_HOST_STATE), 2}});
            break;
        case EVENT_QUEUE:
            enable(0, levels_.queue_host[0] == 0);
            break;
        case EVENT_CTRL:
            levels_.command = 0x00020001;
            ++levels_.command_number;
            changed(event, {{spec::reg(REG_CC_SEQ), levels_.command_number},
                            {spec::reg(REG_CC_STATE), levels_.command}});
            break;
        case EVENT_TABLE:
            levels_.oldest = levels_.oldest == 0 ? 0xFFFFFFFF : 0;
            changed(event, {{spec::reg(REG_TBL_OLDEST), levels_.oldest}});
            break;
        case EVENT_MBOX:
            levels_.mailbox = 0x00140001;
            changed(event, {{spec::reg(REG_MB_STATE), levels_.mailbox}});
            break;
        case EVENT_LINK:
            change_link(levels_.link == 0);
            break;
        default:
            break;
    }
}

void Generator::fire_if_due() {
    if (fires_ns_ && *fires_ns_ <= record_.now_ns()) {
        fires_ns_.reset();
        changed(EVENT_TIMER, {{spec::reg(REG_TIMER_ON), 0}});
    }
}

void Generator::access(std::uint32_t address, bool write) {
    fire_if_due();
    if (before_access) {
        before_access(address, write);
    }
    if (restart_before == accesses_) {
        restart_before.reset();
        throw Restarted{};
    }
    ++accesses_;
}

std::uint32_t Generator::read(std::uint32_t address) {
    access(address, false);
    const std::uint32_t value = value_of(address);
    record_.read_at(address, value);
    return value;
}

void Generator::write(std::uint32_t address, std::uint32_t value) {
    access(address, true);
    record_.write_at(address, value);
    apply(address, value);
    const auto instant = record_.at_last_access();
    if (address == spec::reg(REG_TIMER_CMP)) {
        compare_ = value;
    } else if (address == spec::reg(REG_TIMER_ON)) {
        const auto left = static_cast<std::int32_t>(compare_ - record_.now_us());
        fires_ns_ = left <= 0
                        ? record_.now_ns()
                        : ((record_.now_ns() / 1000) + static_cast<std::uint32_t>(left)) * 1000;
        fire_if_due();
    }
}

// The firmware side: start sequence and passes.

void Generator::start(std::uint32_t cause) {
    // The CPU may restart in the start sequence.
    for (std::uint32_t next = cause; !start_sequence_ends(next); next = 2) {
    }
}

bool Generator::start_sequence_ends(std::uint32_t cause) {
    try {
        start_sequence(cause);
        return true;
    } catch (const Restarted&) {
        return false;
    }
}

void Generator::clear_start() {
    start(0);
    settle();
}

void Generator::start_sequence(std::uint32_t cause) {
    record_.start(cause);
    cause_ = cause;
    ++starts_;
    state_ = 0;
    events_ = 0xDB;
    queues_ = numbers_.queue_mask();
    fires_ns_.reset();
    waiting_ = false;
    idle_ = false;
    run_ = 0;
    rotated_ = EVENT_LINK;
    software_ = kSoftwareAll;
    sweep_requested_ = false;

    pass_time_.reset();
    read_all({spec::reg(REG_HW_ID), spec::reg(REG_HW_CAPS)});
    read_time();
    start_time_ = *pass_time_;
    sweep_due_ = start_time_ + 10'000;
    if (read(spec::kTraceMagicAddress) != 0x54524143) {
        write(spec::kTraceCountAddress, 0);
        write(spec::kTraceMagicAddress, 0x54524143);
    } else {
        if (style_.rewrites_magic) {
            write(spec::kTraceMagicAddress, 0x54524143);
        }
        read(spec::kTraceCountAddress);
    }
    trace(1, read(spec::reg(REG_START_CAUSE)));
    write(spec::reg(REG_FEAT_OFFER_LOW), 0x00CF0020);
    write(spec::reg(REG_FEAT_OFFER_HIGH), 0x10200001);
    arm(sweep_due_);
    write(spec::reg(REG_FW_STATE), 1);
}

void Generator::pass() {
    if (waiting_) {
        record_.add(Observed::wait_end);
        waiting_ = false;
    }
    record_.add(Observed::pass_begin);
    try {
        pass_body();
    } catch (const Restarted&) {
        start(2);
        return;
    }
    record_.add(Observed::pass_end);
    if (idle_ && (events() == 0 || !style_.no_empty_waits)) {
        record_.add(Observed::wait_begin);
        waiting_ = true;
    }
}

void Generator::pass_body() {
    pass_time_.reset();
    if (style_.extra_reads && coin()) {
        read(spec::reg(REG_HW_ID));
    }
    if (style_.time_read == Style::TimeRead::first) {
        read_time();
    }
    const std::uint32_t pending = read(spec::reg(REG_EV_PENDING)) | software_;
    if (style_.time_read == Style::TimeRead::after_events) {
        read_time();
    }
    idle_ = pending == 0;
    if (!idle_) {
        ++run_;
        std::uint32_t event = 0;
        if (run_ % spec::rotating_every() == 0) {
            event = (rotated_ + 1) % 8;
            while ((pending & (1U << event)) == 0) {
                event = (event + 1) % 8;
            }
            rotated_ = event;
        } else {
            while ((pending & (1U << event)) == 0) {
                ++event;
            }
        }
        std::uint32_t queues = 0;
        if (event == EVENT_QUEUE) {
            queues = read(spec::reg(REG_QUEUE_PENDING));
            if ((software_ & 4U) != 0) {
                queues = numbers_.queue_mask();
            }
            if (style_.writes_queue_bit) {
                write(spec::reg(REG_EV_PENDING), 4);
            }
            write(spec::reg(REG_QUEUE_PENDING), queues);
        } else {
            write(spec::reg(REG_EV_PENDING), 1U << event);
        }
        software_ &= ~(1U << event);
        if (after_clear) {
            const auto instant = record_.at_last_access();
            after_clear(event);
        }
        handle(event, queues);
    }
    extra_read();
    read_time();
    write(spec::reg(REG_WDOG_FEED), 0);
}

/// Every use of the pass time calls this. Only the first call reads the register.
void Generator::read_time() {
    if (!pass_time_) {
        pass_time_ = read(spec::reg(REG_TIME_US));
    }
}

void Generator::extra_read() {
    if (style_.extra_reads && coin()) {
        read(pick<std::uint32_t>(
            random_, {spec::reg(REG_LINK_STATE), spec::reg(REG_HOST_STATE), spec::reg(REG_TIME_US),
                      spec::reg(REG_EV_PENDING), spec::queue_reg(1, REG_Q_HOST)}));
        // A read of TIME_US here is the first one if there was none before.
        const auto& last = record_.entries().back();
        if (last.address == spec::reg(REG_TIME_US) && !pass_time_) {
            pass_time_ = last.value;
        }
    }
}

void Generator::read_all(std::vector<std::uint32_t> addresses) {
    if (style_.shuffled_reads) {
        std::ranges::shuffle(addresses, random_);
    }
    for (const std::uint32_t address : addresses) {
        read(address);
        extra_read();
    }
}

void Generator::handle(std::uint32_t event, std::uint32_t queues) {
    // What the handler reads now is what the next sweep expects. No level changes in
    // a handler of a generated record except in the instant of the clear, or by
    // `before_access`, which then sees to it itself.
    switch (event) {
        case EVENT_FATAL: {
            const std::uint32_t misuse = read(spec::reg(REG_ERR_STICKY));
            if (misuse != 0) {
                write(spec::reg(REG_ERR_STICKY), misuse);
                software_ |= 1U << EVENT_TIMER;
                sweep_requested_ = true;
            }
            break;
        }
        case EVENT_HOST:
            served_.host = levels_.host;
            read_all({spec::reg(REG_HOST_STATE)});
            break;
        case EVENT_QUEUE: {
            std::vector<std::uint32_t> addresses;
            for (std::uint32_t queue = 0; queue < numbers_.queues(); ++queue) {
                if ((queues & (1U << queue)) != 0) {
                    addresses.push_back(spec::queue_reg(queue, REG_Q_STATE));
                    addresses.push_back(spec::queue_reg(queue, REG_Q_HOST));
                    served_.queue_host.at(queue) = levels_.queue_host.at(queue);
                }
            }
            read_all(addresses);
            break;
        }
        case EVENT_CTRL:
            served_.command = levels_.command;
            served_.command_number = levels_.command_number;
            read_all({spec::reg(REG_CC_STATE), spec::reg(REG_CC_SEQ)});
            break;
        case EVENT_TABLE:
            served_.oldest = levels_.oldest;
            read_all({spec::reg(REG_TBL_OLDEST), spec::reg(REG_TBL_GEN)});
            break;
        case EVENT_TIMER: {
            read_time();
            const bool due = static_cast<std::int32_t>(*pass_time_ - sweep_due_) >= 0;
            if (due || sweep_requested_) {
                sweep();
                sweep_requested_ = false;
            }
            if (due) {
                sweep_due_ += 10'000;
            }
            arm(sweep_due_);
            break;
        }
        case EVENT_MBOX:
            served_.mailbox = levels_.mailbox;
            read_all({spec::reg(REG_MB_STATE)});
            break;
        default:
            served_.link = levels_.link;
            served_.rate = levels_.rate;
            read_all({spec::reg(REG_LINK_STATE), spec::reg(REG_LINK_RATE)});
            if (status_ != served_.link || style_.rewrites_status) {
                write(spec::reg(REG_HOST_STATUS), served_.link);
            }
            break;
    }
    if (event == EVENT_FATAL || event == EVENT_HOST || event == EVENT_LINK) {
        read_time();
        trace(2, event);
    }
}

std::vector<Generator::SweepLevel> Generator::sweep_levels() {
    const auto level = [](std::uint32_t event, std::uint32_t offset, std::uint32_t expected) {
        return SweepLevel{
            .event = event, .queue = 0, .addresses = {spec::reg(offset)}, .expected = expected};
    };
    std::vector<SweepLevel> levels = {
        level(EVENT_FATAL, REG_ERR_STICKY, 0),
        level(EVENT_HOST, REG_HOST_STATE, served_.host),
        level(EVENT_CTRL, REG_CC_STATE, served_.command),
        level(EVENT_CTRL, REG_CC_SEQ, served_.command_number),
        // TBL_GEN is 0 here. So the table is idle if TBL_OLDEST is 0, too.
        {.event = EVENT_TABLE,
         .queue = 0,
         .addresses = {spec::reg(REG_TBL_GEN), spec::reg(REG_TBL_OLDEST)},
         .expected = served_.oldest},
        level(EVENT_MBOX, REG_MB_STATE, served_.mailbox),
        level(EVENT_LINK, REG_LINK_STATE, served_.link),
        level(EVENT_LINK, REG_LINK_RATE, served_.rate)};
    for (std::uint32_t queue = 0; queue < numbers_.queues(); ++queue) {
        levels.push_back({.event = EVENT_QUEUE,
                          .queue = queue,
                          .addresses = {spec::queue_reg(queue, REG_Q_STATE)},
                          .expected = 0});
        levels.push_back({.event = EVENT_QUEUE,
                          .queue = queue,
                          .addresses = {spec::queue_reg(queue, REG_Q_HOST)},
                          .expected = served_.queue_host.at(queue)});
    }
    if (style_.shuffled_reads) {
        std::ranges::shuffle(levels, random_);
    }
    return levels;
}

bool Generator::bit_is_clear(const SweepLevel& level, std::uint32_t events, std::uint32_t queues) {
    return level.event == EVENT_QUEUE ? (queues & (1U << level.queue)) == 0
                                      : (events & (1U << level.event)) == 0;
}

bool Generator::is_lost(const SweepLevel& level) {
    return level.event == EVENT_QUEUE ? bit_is_clear(level, 0, read(spec::reg(REG_QUEUE_PENDING)))
                                      : bit_is_clear(level, read(spec::reg(REG_EV_PENDING)), 0);
}

void Generator::sweep() {
    using Pending = Style::PendingRead;
    std::vector<SweepLevel> different;
    for (const SweepLevel& level : sweep_levels()) {
        std::uint32_t value = 0;
        for (const std::uint32_t address : level.addresses) {
            value = read(address);
        }
        const bool differs = value != level.expected;
        if (style_.pending_read == Pending::once_at_the_end) {
            if (differs) {
                different.push_back(level);
            }
        } else if (differs || style_.pending_read == Pending::after_each) {
            if (is_lost(level) && differs) {
                software_ |= 1U << level.event;
            }
        }
    }
    if (style_.pending_read == Pending::once_at_the_end) {
        const std::uint32_t events_now = read(spec::reg(REG_EV_PENDING));
        const std::uint32_t queues_now = read(spec::reg(REG_QUEUE_PENDING));
        for (const SweepLevel& level : different) {
            if (bit_is_clear(level, events_now, queues_now)) {
                software_ |= 1U << level.event;
            }
        }
    }
}

void Generator::arm(std::uint32_t deadline) {
    std::uint32_t compare = deadline;
    if (style_.early_deadlines && coin()) {
        // As if a later stage had a deadline 1 to 5 ms before the sweep.
        compare -= static_cast<std::uint32_t>(1'000 + (random_() % 4'000));
        if (static_cast<std::int32_t>(compare - record_.now_us()) <= 10) {
            compare = deadline;
        }
    }
    write(spec::reg(REG_TIMER_CMP), compare);
    write(spec::reg(REG_TIMER_ON), 1);
}

void Generator::trace(std::uint32_t code, std::uint32_t argument) {
    const std::uint32_t count = trace_count_;
    const std::uint32_t slot = 0x40031000 + (8 * (count % 256));
    write(slot, *pass_time_);
    write(slot + 4, code | 0xFF00U | (argument << 16U));
    write(spec::kTraceCountAddress, count + 1);
}

void Generator::settle() {
    while (!waiting_ || events() != 0) {
        pass();
    }
}

void Generator::run_until(std::uint64_t time_ns) {
    while (record_.now_ns() < time_ns) {
        if (!waiting_ || events() != 0) {
            pass();
        } else if (fires_ns_ && *fires_ns_ < time_ns) {
            record_.move_to(std::max(record_.now_ns(), *fires_ns_));
            fire_if_due();
        } else {
            record_.move_to(time_ns);
        }
    }
}

}  // namespace script
