#include "host/random/tests/stand_in.hpp"

#include <unistd.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <set>
#include <span>
#include <utility>

#include "host/checks/spec.hpp"
#include "host/random/operation.hpp"
#include "host/random/tests/stand_in_card.hpp"
#include "host/random/tests/stand_in_reconciler.hpp"
#include "host/reference/command.hpp"
#include "host/reference/settings.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/settings.h"
#include "interface/testbench.hpp"

namespace nic::random {
namespace {

namespace spec = checks::spec;

constexpr std::uint32_t kPriorities = 8;

/// The firmware half, by docs/spec/firmware.md.
class Program {
  public:
    Program(StandInCard& card, const spec::Numbers& numbers, Flaw flaw, Scope scope)
        : card_{&card}, queues_{numbers.queues()}, flaw_{flaw} {
        if (scope >= Scope::queues) {
            reconciler_ = std::make_unique<StandInReconciler>(
                card, numbers, flaw,
                [this](std::uint32_t code, std::uint32_t argument, std::uint32_t queue) {
                    trace(code, argument, queue);
                });
        }
    }

    void start();
    /// Returns whether a handler ran.
    bool pass();

  private:
    /// The step of the execution at which a command waits.
    enum class Step : std::uint8_t { none, begin, complete };

    [[nodiscard]] std::uint32_t get(std::uint32_t offset) { return card_->read(spec::reg(offset)); }
    void set(std::uint32_t offset, std::uint32_t value) { card_->write(spec::reg(offset), value); }
    void trace(std::uint32_t code, std::uint32_t argument, std::uint32_t queue = spec::kNoQueue);

    [[nodiscard]] std::uint32_t host_state();
    [[nodiscard]] std::uint32_t choose(std::uint32_t pending);
    void serve(std::uint32_t event);
    void serve_fatal();
    void serve_queues();
    void serve_command();
    void serve_table();
    void continue_command();
    void serve_timer();
    void serve_link();

    void execute(std::uint32_t slot);
    [[nodiscard]] bool validate();
    void edit();
    void complete(std::uint32_t status);

    void sweep();
    void compare(std::uint32_t event, bool differs);

    StandInCard* card_;
    std::uint32_t queues_;
    Flaw flaw_;

    std::uint32_t software_ = spec::kAllEvents;
    std::uint64_t runs_ = 0;
    std::uint32_t rotated_ = EVENT_LINK;
    std::uint32_t time_us_ = 0;
    std::uint32_t next_sweep_us_ = 0;
    std::uint32_t last_sweep_us_ = 0;
    bool sweep_requested_ = false;
    std::uint32_t records_ = 0;

    // The levels of the last service.
    std::uint32_t host_state_ = 0;
    std::uint32_t slot_ = 0;
    std::uint32_t number_ = 0;
    bool table_idle_ = true;
    std::uint32_t mailbox_ = 0;
    std::uint32_t link_state_ = 0;
    std::uint32_t link_rate_ = 0;

    Step waits_ = Step::none;
    std::uint32_t waiting_number_ = 0;
    ByteString command_;
    reference::Settings wanted_;

    /// Only with queues.
    std::unique_ptr<StandInReconciler> reconciler_;
};

void Program::start() {
    (void)get(REG_HW_ID);
    (void)get(REG_HW_CAPS);
    const std::uint32_t cause = get(REG_START_CAUSE);
    time_us_ = get(REG_TIME_US);
    // The retained RAM holds random data after a power-on.
    if (card_->read(spec::kTraceMagicAddress) == spec::kTraceMagic) {
        records_ = card_->read(spec::kTraceCountAddress);
    } else {
        card_->write(spec::kTraceCountAddress, 0);
        card_->write(spec::kTraceMagicAddress, spec::kTraceMagic);
    }
    trace(spec::kTraceStart, cause);
    set(REG_FEAT_OFFER_LOW, spec::kFeaturesLow);
    set(REG_FEAT_OFFER_HIGH, spec::kFeaturesHigh);
    last_sweep_us_ = time_us_;
    next_sweep_us_ = time_us_ + spec::kSweepPeriodUs;
    set(REG_TIMER_CMP, next_sweep_us_);
    set(REG_TIMER_ON, 1);
    set(REG_FW_STATE, spec::kReady);
}

void Program::trace(std::uint32_t code, std::uint32_t argument, std::uint32_t queue) {
    const std::uint32_t place =
        spec::kTraceBase + (records_ % spec::kTraceRecords * spec::kTraceRecordSize);
    card_->write(place, time_us_);
    card_->write(place + 4, spec::trace_word(code, argument, queue));
    card_->write(spec::kTraceCountAddress, ++records_);
}

std::uint32_t Program::host_state() {
    return reconciler_ ? reconciler_->host_state() : get(REG_HOST_STATE);
}

/// LOP-01 and LOP-02.
std::uint32_t Program::choose(std::uint32_t pending) {
    if (++runs_ % spec::kRotatingEvery != 0) {
        return static_cast<std::uint32_t>(std::countr_zero(pending));
    }
    rotated_ = (rotated_ + 1) % kPriorities;
    while ((pending & spec::bit(rotated_)) == 0) {
        rotated_ = (rotated_ + 1) % kPriorities;
    }
    return rotated_;
}

bool Program::pass() {
    time_us_ = get(REG_TIME_US);
    if (reconciler_) {
        reconciler_->begin_pass(time_us_);
    }
    const std::uint32_t pending = get(REG_EV_PENDING) | software_;
    if (pending != 0) {
        serve(choose(pending));
    }
    if (time_us_ - last_sweep_us_ < spec::kSweepAgeLimitUs) {
        set(REG_WDOG_FEED, 1);
    }
    return pending != 0;
}

void Program::serve(std::uint32_t event) {
    if (event == EVENT_QUEUE) {
        serve_queues();
        return;
    }
    software_ &= ~spec::bit(event);
    set(REG_EV_PENDING, spec::bit(event));
    switch (event) {
        case EVENT_FATAL:
            serve_fatal();
            break;
        case EVENT_HOST:
            host_state_ = host_state();
            trace(spec::kTraceEventServed, EVENT_HOST);
            if (reconciler_) {
                reconciler_->call((1U << queues_) - 1, false);
            }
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
            mailbox_ = get(REG_MB_STATE);
            break;
        case EVENT_LINK:
            serve_link();
            break;
        default:
            break;
    }
}

void Program::serve_fatal() {
    if (const std::uint32_t misuse = get(REG_ERR_STICKY); misuse != 0) {
        set(REG_ERR_STICKY, misuse);
        sweep_requested_ = true;
        software_ |= spec::bit(EVENT_TIMER);
    }
    trace(spec::kTraceEventServed, EVENT_FATAL);
}

void Program::serve_queues() {
    std::uint32_t served = get(REG_QUEUE_PENDING);
    if ((software_ & spec::bit(EVENT_QUEUE)) != 0) {
        served = (1U << queues_) - 1;
    }
    software_ &= ~spec::bit(EVENT_QUEUE);
    set(REG_QUEUE_PENDING, served);
    if (reconciler_) {
        reconciler_->call(served, true);
        return;
    }
    for (std::uint32_t queue = 0; queue < queues_; ++queue) {
        if ((served & (1U << queue)) != 0) {
            (void)card_->read(spec::queue_reg(queue, REG_Q_STATE));
            (void)card_->read(spec::queue_reg(queue, REG_Q_HOST));
        }
    }
}

void Program::serve_link() {
    link_state_ = get(REG_LINK_STATE);
    link_rate_ = get(REG_LINK_RATE);
    set(REG_HOST_STATUS, link_state_ & 1U);
    trace(spec::kTraceEventServed, EVENT_LINK);
}

void Program::serve_command() {
    slot_ = get(REG_CC_STATE);
    number_ = get(REG_CC_SEQ);
    const bool full = (slot_ & 1U) != 0;
    const bool known = waits_ != Step::none && waiting_number_ == number_;
    if (!full || known) {
        // A command that waits does so until a TABLE pass, also if its slot is empty.
        return;
    }
    // Another one has taken its place.
    waits_ = Step::none;
    execute(slot_);
}

/// Steps 2 to 6 of the execution.
void Program::execute(std::uint32_t slot) {
    waiting_number_ = number_;
    command_ = card_->command();
    trace(4, (std::uint32_t{command_.at(0)} << 8U) | command_.at(1));
    if (command_.at(0) == 1 && command_.at(1) == 1) {
        if (flaw_ == Flaw::crash) {
            std::abort();
        }
        while (flaw_ == Flaw::hang) {
            pause();
        }
    }
    constexpr std::uint32_t kCopied = 312;
    for (std::uint32_t offset = 0; offset < std::min(slot >> 16U, kCopied); offset += 4) {
        (void)card_->read(COMMAND_BASE + offset);
    }
    if (!validate()) {
        complete(1);
        return;
    }
    const std::uint32_t oldest = get(REG_TBL_OLDEST);
    if (oldest != get(REG_TBL_GEN)) {
        waits_ = Step::begin;
        return;
    }
    edit();
}

bool Program::validate() {
    const std::uint32_t low = get(REG_FEAT_DRIVER_LOW);
    const std::uint64_t features = (std::uint64_t{get(REG_FEAT_DRIVER_HIGH)} << 32U) | low;
    const auto verdict = reference::judge(command_, features, card_->limits());
    if (flaw_ == Flaw::accepted_wrap &&
        verdict.faults == std::set{reference::Fault::wrapping_count}) {
        command_.at(5) &= 0x7FU;
        const std::size_t second = 6 + (6 * reference::list_counts(command_).unicast);
        command_.at(second + 3) &= 0x7FU;
    } else if (!verdict.ok()) {
        return false;
    }
    const reference::Settings& before = card_->settings();
    wanted_ = reference::apply(command_, before, card_->limits());
    if (flaw_ == Flaw::ignored_vlan && verdict.kind == reference::Kind::vlan_add) {
        std::erase_if(wanted_.vlans, [&](std::uint32_t vlan) {
            return vlan >= 2'048 && !before.vlans.contains(vlan);
        });
    }
    if (flaw_ == Flaw::sticky_overflow) {
        wanted_.multicast_overflow |= before.multicast_overflow;
    }
    return true;
}

void Program::edit() {
    set(REG_TBL_CTL, 1);
    for (const auto& [offset, value] : encode(wanted_)) {
        if (card_->active_word(offset) != value) {
            card_->write(SETTINGS_BASE + offset, value);
        }
    }
    set(REG_TBL_CTL, 2);
    const std::uint32_t oldest = get(REG_TBL_OLDEST);
    if (oldest != get(REG_TBL_GEN) && flaw_ != Flaw::early_completion) {
        waits_ = Step::complete;
        return;
    }
    complete(0);
}

void Program::complete(std::uint32_t status) {
    waits_ = Step::none;
    set(REG_CC_DONE, (waiting_number_ & 0xFFFFU) | (status << 16U));
    slot_ = 0;
    trace(5, status);
}

void Program::serve_table() {
    const std::uint32_t oldest = get(REG_TBL_OLDEST);
    table_idle_ = oldest == get(REG_TBL_GEN);
    if (table_idle_) {
        continue_command();
    }
    if (reconciler_ && reconciler_->waits_for_table()) {
        reconciler_->reset_step();
        // The handler has read the levels again.
        table_idle_ = reconciler_->table_idle().value_or(table_idle_);
    }
}

void Program::continue_command() {
    if (waits_ == Step::none) {
        return;
    }
    const std::uint32_t slot = get(REG_CC_STATE);
    const std::uint32_t number = get(REG_CC_SEQ);
    if ((slot & 1U) == 0 || number != waiting_number_) {
        waits_ = Step::none;
    } else if (waits_ == Step::begin) {
        waits_ = Step::none;
        edit();
    } else {
        complete(0);
    }
}

void Program::serve_timer() {
    const bool due = spec::reached(time_us_, next_sweep_us_);
    if (due || sweep_requested_) {
        sweep();
        last_sweep_us_ = time_us_;
        sweep_requested_ = false;
        next_sweep_us_ += due ? spec::kSweepPeriodUs : 0;
    }
    std::uint32_t next = next_sweep_us_;
    if (reconciler_) {
        if (const std::uint32_t queues = reconciler_->due_queues(); queues != 0) {
            reconciler_->call(queues, false);
        }
        const std::uint32_t deadline = reconciler_->deadline().value_or(next);
        next = deadline - time_us_ < next - time_us_ ? deadline : next;
    }
    set(REG_TIMER_CMP, next);
    set(REG_TIMER_ON, 1);
}

/// LOP-05.
void Program::compare(std::uint32_t event, bool differs) {
    if (differs && (get(REG_EV_PENDING) & spec::bit(event)) == 0) {
        software_ |= spec::bit(event);
    }
}

void Program::sweep() {
    compare(EVENT_FATAL, get(REG_ERR_STICKY) != 0);
    compare(EVENT_HOST, host_state() != host_state_);
    if (reconciler_) {
        software_ |= reconciler_->sweep() ? spec::bit(EVENT_QUEUE) : 0;
    }
    for (std::uint32_t queue = 0; !reconciler_ && queue < queues_; ++queue) {
        // Both levels stay 0 in stage 2.
        (void)card_->read(spec::queue_reg(queue, REG_Q_STATE));
        (void)card_->read(spec::queue_reg(queue, REG_Q_HOST));
    }
    const bool slot_differs = get(REG_CC_STATE) != slot_;
    const bool number_differs = get(REG_CC_SEQ) != number_;
    if (flaw_ == Flaw::forgotten_command) {
        (void)get(REG_EV_PENDING);
    } else {
        compare(EVENT_CTRL, slot_differs || number_differs);
    }
    const std::uint32_t oldest = get(REG_TBL_OLDEST);
    const bool idle = oldest == get(REG_TBL_GEN);
    const bool waits = waits_ != Step::none || (reconciler_ && reconciler_->waits_for_table());
    compare(EVENT_TABLE, idle != (!waits && table_idle_));
    compare(EVENT_MBOX, get(REG_MB_STATE) != mailbox_);
    const bool state_differs = get(REG_LINK_STATE) != link_state_;
    const bool rate_differs = get(REG_LINK_RATE) != link_rate_;
    compare(EVENT_LINK, state_differs || rate_differs);
}

/// Both halves as one machine.
class StandIn final : public Machine {
  public:
    StandIn(Profile profile, const PowerOn& options, Observer& observer, Scheduler& scheduler,
            Flaw flaw, Scope scope)
        : card_{profile, options, observer, scheduler, flaw, scope},
          program_{card_, spec::numbers(profile), flaw, scope} {}

    void run_pass() override {
        if (!started_) {
            started_ = true;
            program_.start();
            return;
        }
        if (waiting_) {
            (void)card_.wait(std::nullopt);
            end_wait();
        }
        pass();
    }
    void run_until(std::uint64_t time_ns) override {
        while (card_.now_ns() < time_ns) {
            if (waiting_) {
                if (!card_.wait(time_ns)) {
                    return;
                }
                end_wait();
            }
            pass();
        }
    }
    void close() override { card_.mark(Observed::closed); }

    [[nodiscard]] std::uint64_t now_ns() const override { return card_.now_ns(); }
    void set_link(bool up, std::uint32_t rate_kbit) override { card_.set_link(up, rate_kbit); }
    void set_host_enable(std::uint32_t queue, bool enabled) override {
        card_.set_host_enable(queue, enabled);
    }
    void set_driver_ok(std::uint64_t features) override { card_.set_driver_ok(features); }
    void request_reset() override { card_.request_reset(); }
    void set_memory(std::span<const GuestRegion> regions) override { card_.set_memory(regions); }
    void set_ring(std::uint32_t queue, const RingSetup& ring) override {
        card_.set_ring(queue, ring);
    }
    void ring_doorbell(std::uint32_t queue) override { card_.ring_doorbell(queue); }
    [[nodiscard]] std::uint16_t next_fetch(std::uint32_t queue) const override {
        return card_.next_fetch(queue);
    }
    void finish_dma(std::uint64_t chain, DmaStep step) override { card_.finish_dma(chain, step); }
    void expire_coalescing(std::uint32_t queue) override { card_.expire_coalescing(queue); }
    [[nodiscard]] std::uint32_t peek(std::uint32_t offset) const override {
        return card_.peek(offset);
    }
    void post_command(std::span<const std::uint8_t> bytes) override { card_.post_command(bytes); }
    void post_request(std::span<const std::uint8_t> bytes) override { card_.post_request(bytes); }
    std::uint64_t receive(std::span<const std::uint8_t> bytes, std::uint64_t arrival_ns,
                          std::uint64_t classify_ns) override {
        return card_.receive(bytes, arrival_ns, classify_ns);
    }
    void read_config() override { card_.read_config(); }
    [[nodiscard]] std::uint32_t active_word(std::uint32_t offset) const override {
        return card_.active_word(offset);
    }
    void hold_old_generation(bool on) override { card_.hold_old_generation(on); }
    void set_misuse(std::uint32_t bits) override { card_.set_misuse(bits); }
    void raise_event(std::uint32_t event) override { card_.raise_event(event); }
    void raise_queue(std::uint32_t queue) override { card_.raise_queue(queue); }
    void lose_next(std::uint32_t event) override { card_.lose_next(event); }
    void restart_cpu(std::uint32_t cause) override { card_.restart_cpu(cause); }

  private:
    void pass() {
        card_.mark(Observed::pass_begin);
        const bool ran = program_.pass();
        card_.mark(Observed::pass_end);
        if (!ran) {
            card_.mark(Observed::wait_begin);
            waiting_ = true;
        }
    }
    void end_wait() {
        waiting_ = false;
        card_.mark(Observed::wait_end);
    }

    StandInCard card_;
    Program program_;
    bool started_ = false;
    bool waiting_ = false;
};

}  // namespace

std::unique_ptr<Machine> make_stand_in(Profile profile, const PowerOn& options, Observer& observer,
                                       Scheduler& scheduler, Flaw flaw, Scope scope) {
    return std::make_unique<StandIn>(profile, options, observer, scheduler, flaw, scope);
}

}  // namespace nic::random
