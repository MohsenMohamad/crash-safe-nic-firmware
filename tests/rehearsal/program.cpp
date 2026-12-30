#include "program.hpp"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "card.hpp"
#include "host/checks/bank.hpp"
#include "host/checks/spec.hpp"
#include "host/reference/command.hpp"
#include "host/reference/settings.hpp"
#include "interface/registers.h"
#include "interface/settings.h"

namespace rehearsal {

namespace spec = nic::checks::spec;
using nic::reference::Fault;
using nic::reference::Kind;
using nic::reference::Settings;
using nic::reference::Verdict;

namespace {

constexpr std::uint32_t kDeadlineUs = 20'000;
constexpr std::uint32_t kPeriodUs = 10'000;
constexpr std::uint32_t kSweepAgeUs = 50'000;
constexpr std::uint32_t kLargestCopy = 312;
constexpr std::uint32_t kBegin = 1;
constexpr std::uint32_t kCommit = 2;
constexpr std::uint32_t kDefaults = 3;

bool reached(std::uint32_t now, std::uint32_t deadline) {
    return static_cast<std::int32_t>(now - deadline) >= 0;
}

/// The number of `size` bytes at `place`.
std::uint32_t number(const std::vector<std::uint8_t>& bytes, std::size_t place, std::size_t size) {
    std::uint32_t value = 0;
    for (std::size_t i = 0; i < size && place + i < bytes.size(); ++i) {
        value |= std::uint32_t{bytes[place + i]} << (8 * i);
    }
    return value;
}

}  // namespace

std::uint32_t Program::read(std::uint32_t offset) { return card_->read(spec::reg(offset)); }

void Program::write(std::uint32_t offset, std::uint32_t value) {
    card_->write(spec::reg(offset), value);
}

void Program::read_time() {
    if (!pass_time_) {
        pass_time_ = read(REG_TIME_US);
    }
}

/// Reads that no rule asks for and none forbids.
void Program::extra_read() {
    if (!read_more_ && maybe() && maybe()) {
        read_more_ = true;
        const std::vector<std::uint32_t> offsets = {REG_LINK_RATE, REG_BOOT_COUNT, REG_TBL_GEN,
                                                    REG_TBL_OLDEST,
                                                    std::uint32_t{SETTINGS_BASE} - REGISTER_BASE};
        read(offsets[random_() % offsets.size()]);
    }
}

void Program::read_shuffled(std::vector<std::uint32_t> offsets) {
    if (habits_.seed != 0) {
        std::ranges::shuffle(offsets, random_);
    }
    for (const std::uint32_t offset : offsets) {
        read(offset);
    }
}

void Program::trace(std::uint32_t code, std::uint32_t argument, std::uint32_t queue) {
    read_time();
    const std::uint32_t count = card_->read(spec::kTraceCountAddress);
    const std::uint32_t slot =
        spec::kTraceBase + (count % spec::kTraceRecords * spec::kTraceRecordSize);
    card_->write(slot, pass_time_.value_or(0));
    card_->write(slot + 4, code | (queue << 8U) | (argument << 16U));
    card_->write(spec::kTraceCountAddress, count + 1);
}

/// For the next sweep or an earlier deadline.
void Program::arm() {
    std::uint32_t due = sweep_due_;
    for (const auto& visit : visits_) {
        const std::uint32_t end = visit ? deadline_of(*visit) : due;
        if (!reached(end, due) && !has("timer for sweeps only")) {
            due = end;
        }
    }
    write(REG_TIMER_CMP, due);
    write(REG_TIMER_ON, 1);
}

void Program::start() {
    failed_ = false;
    idle_ = false;
    run_ = 0;
    rotated_ = EVENT_LINK;
    software_ = 0xFF;
    last_ = {};
    sweep_requested_ = false;
    execution_.reset();
    visits_ = {};
    recovering_ = 0;
    leaving_ = 0;
    defaults_done_ = false;
    reset_waits_ = false;
    pass_time_.reset();
    const std::uint32_t identity = read(REG_HW_ID);
    const std::uint32_t sizes = read(REG_HW_CAPS);
    limits_ = {
        .pairs = sizes & 0xFFU, .unicast = (sizes >> 16U) & 0xFFU, .multicast = sizes >> 24U};
    if (identity != 0x4E494331 || ((sizes >> 8U) & 0xFFU) != 1 || limits_.pairs < 1 ||
        limits_.pairs > 4 || (!has("F-119") && (limits_.unicast > 16 || limits_.multicast > 32))) {
        failed_ = true;
        write(REG_FW_STATE, 2);
        return;
    }
    read_time();
    last_sweep_ = pass_time_.value_or(0);
    sweep_due_ = last_sweep_ + kPeriodUs;
    if (card_->read(spec::kTraceMagicAddress) != spec::kTraceMagic) {
        card_->write(spec::kTraceCountAddress, 0);
        card_->write(spec::kTraceMagicAddress, spec::kTraceMagic);
    }
    trace(1, read(REG_START_CAUSE));
    write(REG_FEAT_OFFER_LOW, 0x00CF0020);
    write(REG_FEAT_OFFER_HIGH, 0x10200001);
    arm();
    write(REG_FW_STATE, 1);
}

std::uint32_t Program::choose(std::uint32_t pending) {
    ++run_;
    auto event = static_cast<std::uint32_t>(std::countr_zero(pending));
    if (run_ % 4 == 0) {
        event = (rotated_ + 1) % EVENT_COUNT;
        while ((pending & (1U << event)) == 0) {
            event = (event + 1) % EVENT_COUNT;
        }
        rotated_ = event;
    }
    return event;
}

/// Returns the queues to serve.
std::uint32_t Program::clear(std::uint32_t event) {
    const bool by_software = ((software_ >> event) & 1U) != 0;
    software_ &= ~(1U << event);
    if (event != EVENT_QUEUE) {
        write(REG_EV_PENDING, 1U << event);
        return 0;
    }
    std::uint32_t queues = read(REG_QUEUE_PENDING);
    if (by_software) {
        queues = card_->numbers().queue_mask();
    }
    write(REG_QUEUE_PENDING, queues);
    return queues;
}

void Program::pass() {
    pass_time_.reset();
    pass_rate_.reset();
    read_more_ = false;
    if (failed_) {
        write(REG_WDOG_FEED, 0);
        return;
    }
    if (!maybe()) {
        read_time();
    }
    const std::uint32_t pending = read(REG_EV_PENDING) | software_;
    idle_ = pending == 0;
    if (!idle_) {
        served_ = choose(pending);
        const std::uint32_t queues = clear(served_);
        handle(served_, queues);
        extra_read();
    }
    read_time();
    if (pass_time_.value_or(0) - last_sweep_ < kSweepAgeUs) {
        write(REG_WDOG_FEED, 0);
    }
}

void Program::handle(std::uint32_t event, std::uint32_t queues) {
    switch (event) {
        case EVENT_FATAL:
            serve_fatal();
            break;
        case EVENT_HOST:
            serve_host();
            break;
        case EVENT_QUEUE:
            serve_queues(queues);
            break;
        case EVENT_CTRL:
            serve_command();
            break;
        case EVENT_TABLE:
            serve_table();
            break;
        case EVENT_TIMER:
            serve_timer();
            break;
        case EVENT_MBOX:
            last_.mailbox = read(REG_MB_STATE);
            break;
        default:
            serve_link();
            break;
    }
}

void Program::serve_fatal() {
    if (const std::uint32_t misuse = read(REG_ERR_STICKY); misuse != 0) {
        write(REG_ERR_STICKY, misuse);
        sweep_requested_ = true;
        software_ |= 1U << EVENT_TIMER;
    }
    trace(2, EVENT_FATAL);
}

void Program::serve_link() {
    last_.link = read(REG_LINK_STATE);
    last_.rate = read(REG_LINK_RATE);
    write(REG_HOST_STATUS, last_.link);
    trace(2, EVENT_LINK);
}

void Program::serve_host() {
    last_.host = read(REG_HOST_STATE);
    trace(2, EVENT_HOST);
    if (habits_.part >= 1) {
        reconcile(card_->numbers().queue_mask(), last_.host);
    }
}

void Program::write_rate(std::uint32_t queue) {
    const std::uint32_t base = REG_QUEUE_BASE + (queue * REG_QUEUE_STRIDE);
    if (!pass_rate_) {
        pass_rate_ = read(REG_LINK_RATE);
    }
    const std::uint32_t link_rate = *pass_rate_;
    const bool burst_first = maybe();
    if (burst_first) {
        write(base + REG_Q_BURST, spec::kStartBurst);
    }
    if (has("rate above the link")) {
        write(base + REG_Q_RATE, link_rate + 1);
    }
    if (!has("no rate")) {
        write(base + REG_Q_RATE, (link_rate / 1024) + (has("wrong floor") ? 1 : 0));
    }
    if (!burst_first && !has("F-88")) {
        write(base + REG_Q_BURST, spec::kStartBurst + (has("wrong burst") ? 1 : 0));
    }
}

void Program::command_queue(std::uint32_t queue, std::uint32_t command) {
    const std::uint32_t base = REG_QUEUE_BASE + (queue * REG_QUEUE_STRIDE);
    const bool rated = queue % 2 == 1 && (command == spec::kStartQueue ||
                                          (command == spec::kResumeQueue && !has("RESUME bare")));
    if (rated && !has("F-18")) {
        write_rate(queue);
    }
    const bool trace_first = maybe();
    if (trace_first) {
        trace(spec::kTraceQueueCommand, command, queue);
    }
    write(base + REG_Q_CMD, command);
    if (!trace_first && !has("no record of a command")) {
        trace(spec::kTraceQueueCommand, command, queue);
    }
    if (rated && has("F-18")) {
        write_rate(queue);
    }
    if (command == spec::kResumeQueue && queue + 1 == card_->numbers().queues()) {
        old_number_ = last_.command_number;
    }
}

std::uint32_t Program::deadline_of(const Visit& visit) const {
    const bool early =
        has("F-14") || (has("early end of ABORTING") && visit.state == spec::kAborting);
    return visit.start_us + (early ? 10'000 : kDeadlineUs);
}

/// DEV-01, for the visit of this state.
bool Program::deadline_is_over(std::uint32_t queue, std::uint32_t state) {
    read_time();
    const std::uint32_t now = pass_time_.value_or(0);
    auto& visit = visits_.at(queue);
    if (!visit || visit->state != state) {
        visit = Visit{.state = state, .start_us = now};
    }
    const std::uint32_t deadline = deadline_of(*visit);
    return has("F-12") ? now >= deadline : reached(now, deadline);
}

std::uint32_t Program::decide(std::uint32_t queue, std::uint32_t state, bool enabled,
                              std::uint32_t host_state) {
    const std::uint32_t bit = 1U << queue;
    const bool reset = (host_state & spec::kResetRequest) != 0;
    if (state != spec::kStopping && state != spec::kAborting) {
        visits_.at(queue).reset();
    }
    if (state == spec::kHalted) {
        recovering_ &= ~bit;
    }
    const bool wanted = (enabled || has("START of a queue that is off")) &&
                        host_state == spec::kDriverOk && (recovering_ & bit) == 0;
    if (state == spec::kDisabled) {
        return wanted && !has("no START") ? spec::kStartQueue : 0;
    }
    return habits_.part < 2 ? 0 : decide_running(queue, state, wanted, reset);
}

/// The rows of a queue that was started.
std::uint32_t Program::decide_running(std::uint32_t queue, std::uint32_t state, bool wanted,
                                      bool reset) {
    const std::uint32_t bit = 1U << queue;
    switch (state) {
        case spec::kRun:
        case spec::kError:
            if (reset) {
                return spec::kAbortQueue;
            }
            leaving_ |= wanted ? 0 : bit;
            return wanted ? 0 : spec::kStopQueue;
        case spec::kStopping:
            if (reset && !has("F-92")) {
                return spec::kAbortQueue;
            }
            return !(wanted && has("F-13")) && deadline_is_over(queue, state) ? spec::kAbortQueue
                                                                              : 0;
        case spec::kAborting:
            return deadline_is_over(queue, state) ? spec::kForceQueue : 0;
        case spec::kHalted: {
            const bool forgets = has("F-94") && (leaving_ & bit) != 0;
            leaving_ &= ~bit;
            if (reset) {
                return spec::kReleaseQueue;
            }
            return wanted && !forgets ? spec::kResumeQueue : 0;
        }
        default:
            return 0;
    }
}

bool Program::call(std::uint32_t queue, std::uint32_t host_state) {
    const std::uint32_t base = REG_QUEUE_BASE + (queue * REG_QUEUE_STRIDE);
    const std::uint32_t state = read(base + REG_Q_STATE);
    const std::uint32_t enabled = read(base + REG_Q_HOST);
    if (has("HOST_STATE behind Q_STATE") && queue == 0) {
        read(REG_HOST_STATE);
    }
    if (served_ == EVENT_QUEUE) {
        last_.queue_state.at(queue) = state;
        last_.queue_host.at(queue) = enabled;
    }
    if (has("F-64") && state == spec::kError && read(base + REG_Q_ERR) == 3) {
        write(REG_PANIC, 1);
    }
    const std::uint32_t command = decide(queue, state, enabled == 1, host_state);
    if (command == 0) {
        return false;
    }
    command_queue(queue, command);
    if (!maybe()) {
        visits_.at(queue).reset();
    }
    if (command == spec::kStartQueue && has("second START")) {
        command_queue(queue, command);
    }
    return command == spec::kForceQueue && !has("one call with FORCE");
}

void Program::reconcile(std::uint32_t queues, std::uint32_t host_state) {
    if (has("F-55") && served_ != EVENT_TIMER) {
        read_time();
        for (auto& visit : visits_) {
            if (visit) {
                visit->start_us = pass_time_.value_or(0);
            }
        }
    }
    if (has("F-16") && host_state == spec::kResetRequest && !defaults_done_) {
        commit_defaults();
    }
    for (std::uint32_t queue = 0; queue < card_->numbers().queues(); ++queue) {
        // QRC-06: once more behind FORCE.
        while (((queues >> queue) & 1U) != 0 && call(queue, host_state)) {
        }
    }
    if (host_state == spec::kResetRequest) {
        step_reset();
    } else {
        defaults_done_ = false;
        reset_waits_ = false;
    }
}

void Program::commit_defaults() {
    defaults_done_ = true;
    if (has("no defaults")) {
        return;
    }
    for (int round = 0; round < (has("defaults twice") ? 2 : 1); ++round) {
        const std::uint32_t seventh = SET_COALESCING + (7 * SET_COALESCING_STRIDE);
        const std::uint32_t packets = card_->active_word(seventh + SET_MAX_PACKETS);
        write(REG_TBL_CTL, kBegin);
        write(REG_TBL_CTL, kDefaults);
        if (has("F-17")) {
            card_->write(SETTINGS_BASE + seventh + SET_MAX_PACKETS, packets);
        }
        if (has("changed defaults")) {
            write(std::uint32_t{SETTINGS_BASE} - REGISTER_BASE + SET_RX_MODE, 1);
        }
        write(REG_TBL_CTL, kCommit);
    }
}

/// Steps 2 and 3 of the host reset.
void Program::step_reset() {
    reset_waits_ = false;
    for (std::uint32_t queue = 0; queue < card_->numbers().queues(); ++queue) {
        if (read(REG_QUEUE_BASE + (queue * REG_QUEUE_STRIDE) + REG_Q_STATE) != spec::kDisabled) {
            return;
        }
    }
    const auto waits = [&] {
        reset_waits_ = read(REG_TBL_OLDEST) != read(REG_TBL_GEN);
        return reset_waits_;
    };
    if (waits()) {
        return;
    }
    if (!defaults_done_) {
        commit_defaults();
        if (waits() && !has("F-15")) {
            return;
        }
    }
    if (has("no end of the reset")) {
        return;
    }
    write(REG_RESET_DONE, 1);
    if (!has("no record of the reset")) {
        trace(spec::kTraceResetDone, 0);
    }
    defaults_done_ = false;
    reset_waits_ = false;
}

void Program::serve_queues(std::uint32_t queues) {
    if (habits_.part >= 1) {
        reconcile(queues, read(REG_HOST_STATE));
        return;
    }
    for (std::uint32_t queue = 0; queue < card_->numbers().queues(); ++queue) {
        if (((queues >> queue) & 1U) != 0) {
            const std::uint32_t base = REG_QUEUE_BASE + (queue * REG_QUEUE_STRIDE);
            last_.queue_state.at(queue) = read(base + REG_Q_STATE);
            last_.queue_host.at(queue) = read(base + REG_Q_HOST);
        }
    }
}

void Program::serve_timer() {
    read_time();
    const bool due = reached(pass_time_.value_or(0), sweep_due_);
    std::uint32_t queues = 0;
    for (std::uint32_t queue = 0; queue < card_->numbers().queues(); ++queue) {
        const auto& visit = visits_.at(queue);
        queues |= visit && deadline_is_over(queue, visit->state) ? 1U << queue : 0U;
    }
    if (due || sweep_requested_) {
        queues |= sweep();
        sweep_requested_ = false;
    }
    if (queues != 0) {
        reconcile(queues, read(REG_HOST_STATE));
    }
    if (due) {
        last_sweep_ = pass_time_.value_or(0);
        sweep_due_ += kPeriodUs;
    }
    arm();
}

/// HLT-01, for these queues.
std::uint32_t Program::too_old(std::uint32_t queues) {
    std::uint32_t old = 0;
    for (std::uint32_t queue = 0; queue < card_->numbers().queues(); ++queue) {
        if ((queues & (1U << queue)) != 0 &&
            read(REG_QUEUE_BASE + (queue * REG_QUEUE_STRIDE) + REG_Q_AGE_US) >
                (has("late recovery") ? 50'000 : kDeadlineUs)) {
            old |= 1U << queue;
        }
    }
    return old;
}

/// Returns the queues that a stuck operation has put under recovery.
std::uint32_t Program::sweep() {
    std::uint32_t stuck = 0;
    std::uint32_t different = 0;
    std::uint32_t different_queues = 0;
    std::uint32_t running = 0;
    // The place of a read in its pass is free.
    const bool ages_last = habits_.freedom == "ages behind the states" || habits_.seed % 3 == 2;
    const auto compare = [&](std::uint32_t event, bool differs) {
        different |= differs ? 1U << event : 0U;
    };
    compare(EVENT_FATAL, read(REG_ERR_STICKY) != 0);
    const std::uint32_t host_state = read(REG_HOST_STATE);
    compare(EVENT_HOST, host_state != last_.host);
    for (std::uint32_t queue = 0; queue < card_->numbers().queues(); ++queue) {
        const std::uint32_t base = REG_QUEUE_BASE + (queue * REG_QUEUE_STRIDE);
        const std::uint32_t now = read(base + REG_Q_STATE);
        const bool state = now != last_.queue_state.at(queue);
        const bool runs = now == spec::kRun || now == spec::kError;
        if (habits_.part >= 2 && runs && host_state != spec::kResetRequest &&
            !has("no look at the age")) {
            running |= 1U << queue;
        }
        if (!ages_last) {
            stuck |= too_old(running & (1U << queue));
        }
        const bool host = read(base + REG_Q_HOST) != last_.queue_host.at(queue);
        different_queues |= state || host ? 1U << queue : 0U;
    }
    if (ages_last) {
        stuck = too_old(running);
    }
    compare(EVENT_CTRL, read(REG_CC_STATE) != last_.command);
    compare(EVENT_CTRL, read(REG_CC_SEQ) != last_.command_number);
    const std::uint32_t oldest = read(REG_TBL_OLDEST);
    const bool idle = oldest == read(REG_TBL_GEN);
    // While a command waits, the end of the wait is the news.
    const bool waits = (execution_.has_value() || reset_waits_) && !has("F-113");
    compare(EVENT_TABLE, idle != (!waits && last_.table_idle));
    compare(EVENT_MBOX, read(REG_MB_STATE) != last_.mailbox);
    compare(EVENT_LINK, read(REG_LINK_STATE) != last_.link);
    compare(EVENT_LINK, read(REG_LINK_RATE) != last_.rate);
    const std::uint32_t events = read(REG_EV_PENDING);
    const std::uint32_t queues = read(REG_QUEUE_PENDING);
    software_ |= different & ~events;
    software_ |= (different_queues & ~queues) != 0 ? 1U << EVENT_QUEUE : 0U;
    recovering_ |= stuck;
    return stuck;
}

// Control commands

void Program::serve_command() {
    last_.command = read(REG_CC_STATE);
    last_.command_number = read(REG_CC_SEQ);
    if ((last_.command & 1U) == 0) {
        if (has("an empty slot drops the command")) {
            execution_.reset();
        }
        return;
    }
    if (execution_ && execution_->number == last_.command_number && !has("F-117")) {
        return;
    }
    std::optional<Execution> old;
    if (has("a wrong command drops nothing")) {
        old = execution_;
    }
    begin_execution(last_.command_number);
    if (old && !execution_) {
        execution_ = std::move(old);
    }
}

void Program::serve_table() {
    const std::uint32_t oldest = read(REG_TBL_OLDEST);
    last_.table_idle = oldest == read(REG_TBL_GEN);
    if (execution_) {
        go_on_waiting(*execution_);
    }
    if (habits_.part >= 1 && !execution_ && read(REG_HOST_STATE) == spec::kResetRequest) {
        step_reset();
    }
}

void Program::go_on_waiting(Execution& execution) {
    if (!last_.table_idle && !has("F-81")) {
        return;
    }
    if (has("F-74") && execution.committed) {
        read_time();
        if (!reached(pass_time_.value_or(0), execution.since_us + 20'000)) {
            return;
        }
    }
    if (!has("F-09") && (read(REG_CC_STATE) == 0 || (read(REG_CC_SEQ) != execution.number))) {
        execution_.reset();
        return;
    }
    go_on(execution);
}

void Program::begin_execution(std::uint32_t number) {
    features_ = (std::uint64_t{read(REG_FEAT_DRIVER_HIGH)} << 32U) | read(REG_FEAT_DRIVER_LOW);
    Execution& execution =
        execution_.emplace(Execution{.number = number, .bytes = card_->command()});
    const auto& bytes = execution.bytes;
    const std::uint32_t code = bytes[1] | (std::uint32_t{bytes[0]} << 8U);
    const bool trace_first = maybe();
    if (trace_first) {
        trace(4, code);
    }
    read_command(bytes);
    if (!trace_first) {
        trace(4, code);
    }
    const Verdict verdict = judge(bytes);
    if (has("F-03") && verdict.kind == Kind::rss_config && !verdict.ok()) {
        write(REG_TBL_CTL, kBegin);
        write(REG_TBL_CTL, kCommit);
    }
    if (!verdict.ok()) {
        finish(number, 1);
        return;
    }
    go_on(execution);
}

/// Up to 312 bytes. Of a longer MAC_TABLE_SET the counts and the entries that are stored.
void Program::read_command(const std::vector<std::uint8_t>& bytes) {
    std::vector<std::uint32_t> words;
    const auto size = static_cast<std::uint32_t>(bytes.size());
    const auto take = [&](std::uint32_t first, std::uint32_t end) {
        for (std::uint32_t word = first / 4; word * 4 < std::min(end, size) && word < 1024;
             ++word) {
            if (!std::ranges::contains(words, word)) {
                words.push_back(word);
            }
        }
    };
    const bool long_list = size > kLargestCopy && bytes[0] == 1 && bytes[1] == 0;
    if (has("F-59") && long_list) {
        take(0, size);
    } else if (!long_list) {
        take(0, std::min(size, kLargestCopy));
    } else {
        take(0, 6);
        const std::uint32_t unicast = number(bytes, 2, 4);
        const std::uint64_t second = 6 + (std::uint64_t{6} * unicast);
        if (size <= COMMAND_SIZE && second + 4 <= size) {
            const auto place = static_cast<std::uint32_t>(second);
            const std::uint32_t multicast = number(bytes, place, 4);
            const std::uint32_t stored = multicast > limits_.multicast ? 0 : multicast;
            take(place, place + 4 + (6 * stored));
        }
    }
    if (habits_.seed != 0) {
        std::ranges::shuffle(words, random_);
        if (maybe() && size < kLargestCopy - 8) {
            // A word behind the command.
            words.push_back((size + 7) / 4);
        }
    }
    for (const std::uint32_t word : words) {
        card_->read(COMMAND_BASE + (word * 4));
    }
    if (has("F-42") && size >= 8) {
        card_->read(COMMAND_BASE + 4);
    }
}

/// The verdict of the reference model, unless a defect is planted.
Verdict Program::judge(const std::vector<std::uint8_t>& bytes) {
    std::vector<std::uint8_t> seen = bytes;
    std::uint64_t features = features_;
    if (has("F-49")) {
        features |= std::uint64_t{1} << 53U;
    }
    if (has("F-95") && bytes.size() > COMMAND_SIZE) {
        features |= std::uint64_t{1} << 18U;
    }
    Verdict verdict = nic::reference::judge(seen, features, limits_);
    const bool rss = verdict.kind == Kind::rss_config && bytes.size() >= 60;
    const auto accept = [&](bool when) {
        if (when) {
            verdict.faults.clear();
        }
    };
    if (rss && has("F-04") && verdict.ok()) {
        const std::uint32_t entries = number(bytes, 6, 2) + 1;
        const std::uint32_t largest = number(bytes, 10 + (2 * entries), 2);
        for (std::uint32_t i = 0; i < entries; ++i) {
            if (number(bytes, 10 + (2 * i), 2) >= largest) {
                verdict.faults.insert(Fault::wrong_value);
            }
        }
    }
    accept(has("F-01") && verdict.faults == std::set{Fault::wrapping_count});
    accept(has("F-05") && verdict.kind == Kind::rss_config && number(bytes, 6, 2) == 0xFFFF);
    accept(has("F-115") && bytes.size() > kLargestCopy && verdict.kind == Kind::mac_table_set);
    accept(has("F-116") && rss && verdict.faults == std::set{Fault::wrong_value});
    if (has("F-51") && verdict.kind == Kind::vlan_del && verdict.ok() &&
        !active().vlans.contains(number(bytes, 2, 2))) {
        verdict.faults.insert(Fault::wrong_value);
    }
    return verdict;
}

Settings Program::active() const {
    std::vector<std::uint32_t> words;
    for (std::uint32_t offset = 0; offset < 0x580; offset += 4) {
        words.push_back(card_->active_word(offset));
    }
    return nic::checks::decode(words, limits_).settings;
}

Settings Program::after(const std::vector<std::uint8_t>& bytes, const Settings& before) const {
    if (!nic::reference::judge(bytes, ~std::uint64_t{0}, limits_).ok()) {
        // A defect has let it through.
        return before;
    }
    Settings settings = nic::reference::apply(bytes, before, limits_);
    const Kind kind = nic::reference::kind_of(bytes);
    if (kind == Kind::mac_table_set) {
        if (has("F-02")) {
            settings.unicast_overflow = false;
        }
        if (has("F-50") && settings.multicast_overflow) {
            settings.multicast_overflow = false;
            settings.unicast_overflow = true;
        }
        if (bytes.size() > COMMAND_SIZE && has("F-08")) {
            settings.multicast_overflow = false;
        }
        if (bytes.size() > COMMAND_SIZE && has("F-96")) {
            settings.unicast = before.unicast;
            settings.multicast = before.multicast;
        }
    }
    if (has("F-06") && kind == Kind::vq_pairs_set) {
        settings.rss = before.rss;
    }
    if (has("F-53") && (kind == Kind::coal_tx_set || kind == Kind::coal_rx_set)) {
        for (std::uint32_t queue = 2 * settings.pairs; queue < 2 * limits_.pairs; ++queue) {
            settings.coalescing[queue] = before.coalescing.at(queue);
        }
    }
    if (has("F-120") && kind == Kind::promisc) {
        settings.all_multicast = false;
        settings.unicast_overflow = false;
        settings.multicast_overflow = false;
    }
    return settings;
}

void Program::go_on(Execution& execution) {
    if (!execution.committed) {
        const std::uint32_t oldest = read(REG_TBL_OLDEST);
        if (oldest != read(REG_TBL_GEN) && !has("F-81")) {
            return;
        }
        change_settings(execution.bytes);
        if (has("F-82")) {
            return;
        }
        execution.committed = true;
        execution.since_us = pass_time_.value_or(0);
        std::uint32_t now_oldest = read(REG_TBL_OLDEST);
        const std::uint32_t generation = read(REG_TBL_GEN);
        for (int i = 0; has("F-58") && i < 100 && now_oldest != generation; ++i) {
            now_oldest = read(REG_TBL_OLDEST);
        }
        const Kind kind = nic::reference::kind_of(execution.bytes);
        if (has("F-93") && kind != Kind::vq_pairs_set && kind != Kind::rss_config) {
            now_oldest = generation;
        }
        const bool waits = has("F-118") ? now_oldest < generation : now_oldest != generation;
        if (waits && !has("F-07")) {
            return;
        }
    }
    finish(execution.number, 0);
}

void Program::change_settings(const std::vector<std::uint8_t>& bytes) {
    const Settings before = active();
    if (has("F-52") && nic::reference::kind_of(bytes) == Kind::mac_addr_set) {
        commit_mac_in_two_steps(bytes);
        return;
    }
    write(REG_TBL_CTL, kBegin);
    extra_read();
    if (has("F-79") && bytes.size() > 208 - 2 &&
        nic::reference::kind_of(bytes) == Kind::mac_table_set &&
        nic::reference::list_counts(bytes).multicast > limits_.multicast) {
        const std::uint32_t end = SET_MULTICAST + (limits_.multicast * SET_FILTER_STRIDE);
        card_->write(SETTINGS_BASE + end, 0);
    }
    edit(before, after(bytes, before));
    if (!has("F-82")) {
        write(REG_TBL_CTL, kCommit);
    }
}

void Program::commit_mac_in_two_steps(const std::vector<std::uint8_t>& bytes) {
    write(REG_TBL_CTL, kBegin);
    card_->write(std::uint32_t{SETTINGS_BASE} + SET_MAC_LOW, number(bytes, 2, 4));
    write(REG_TBL_CTL, kCommit);
    write(REG_TBL_CTL, kBegin);
    card_->write(std::uint32_t{SETTINGS_BASE} + SET_MAC_HIGH, number(bytes, 6, 2));
    write(REG_TBL_CTL, kCommit);
}

/// Writes the words that change. The freedoms: any order, a word that keeps its value,
/// anything in a word that is no setting and in reserved bits, and reads of all these.
void Program::edit(const Settings& before, const Settings& wanted) {
    const auto old_words = encode(before);
    const auto new_words = encode(wanted);
    std::vector<std::pair<std::uint32_t, std::uint32_t>> writes;
    for (std::uint32_t i = 0; i < new_words.size(); ++i) {
        if (old_words[i] != new_words[i]) {
            writes.emplace_back(i * 4, new_words[i]);
        }
    }
    if (habits_.seed != 0) {
        writes.emplace_back(SET_PAIRS, wanted.pairs);
        if (wanted.unicast.size() < limits_.unicast) {
            const auto unused = static_cast<std::uint32_t>(wanted.unicast.size());
            writes.emplace_back(SET_UNICAST + (unused * SET_FILTER_STRIDE), 0xDEADBEEF);
            writes.emplace_back(SET_UNICAST + (unused * SET_FILTER_STRIDE) + SET_FILTER_HIGH,
                                0xDEADBEEF);
        }
        if (!wanted.rss) {
            writes.emplace_back(SET_HASH_TYPES, 0xFFFFFFFF);
        }
        std::ranges::shuffle(writes, random_);
    }
    for (const auto& [offset, value] : writes) {
        const std::uint32_t reserved = habits_.seed != 0 ? reserved_bits(offset) : 0;
        card_->write(SETTINGS_BASE + offset, value | reserved);
        if (reserved != 0 && maybe()) {
            card_->read(SETTINGS_BASE + offset);
        }
    }
}

void Program::finish(std::uint32_t number, std::uint32_t status) {
    execution_.reset();
    if (has("F-107") && old_number_) {
        number = std::exchange(old_number_, std::nullopt).value_or(number);
    }
    write(REG_CC_DONE, (has("F-114") ? number & 0x1FFFFU : number & 0xFFFFU) | (status << 16U));
    trace(5, status);
    last_.command = 0;
    if (served_ == EVENT_TABLE) {
        last_.table_idle = true;
    }
}

}  // namespace rehearsal
