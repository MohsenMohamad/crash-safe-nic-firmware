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
#include "host/random/tests/stand_in_memory.hpp"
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
using Step = FirmwareMemory::Step;

/// The firmware half, by docs/spec/firmware.md.
class Program {
  public:
    Program(StandInCard& card, const spec::Numbers& numbers, Flaw flaw, Scope scope)
        : card_{&card}, queues_{numbers.queues()}, flaw_{flaw} {
        if (scope >= Scope::queues) {
            reconciler_ = std::make_unique<StandInReconciler>(
                card, memory_.reconciler, numbers, flaw,
                [this](std::uint32_t code, std::uint32_t argument, std::uint32_t queue) {
                    trace(code, argument, queue);
                });
        }
    }

    void start();
    /// Returns whether a handler ran.
    bool pass();
    [[nodiscard]] FirmwareMemory& memory() { return memory_; }
    [[nodiscard]] const FirmwareMemory& memory() const { return memory_; }

  private:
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
    /// The settings that the command makes.
    [[nodiscard]] reference::Settings wanted() const;
    void wait_no_more();
    void edit();
    void complete(std::uint32_t status);

    void sweep();
    void compare(std::uint32_t event, bool differs);

    StandInCard* card_;
    std::uint32_t queues_;
    Flaw flaw_;

    FirmwareMemory memory_;
    /// Only within a pass.
    ByteString command_;

    /// Only with queues.
    std::unique_ptr<StandInReconciler> reconciler_;
};

void Program::start() {
    (void)get(REG_HW_ID);
    (void)get(REG_HW_CAPS);
    const std::uint32_t cause = get(REG_START_CAUSE);
    memory_.time_us = get(REG_TIME_US);
    // The retained RAM holds random data after a power-on.
    if (card_->read(spec::kTraceMagicAddress) == spec::kTraceMagic) {
        memory_.records = card_->read(spec::kTraceCountAddress);
    } else {
        card_->write(spec::kTraceCountAddress, 0);
        card_->write(spec::kTraceMagicAddress, spec::kTraceMagic);
    }
    trace(spec::kTraceStart, cause);
    set(REG_FEAT_OFFER_LOW, spec::kFeaturesLow);
    set(REG_FEAT_OFFER_HIGH, spec::kFeaturesHigh);
    memory_.last_sweep_us = memory_.time_us;
    memory_.next_sweep_us = memory_.time_us + spec::kSweepPeriodUs;
    set(REG_TIMER_CMP, memory_.next_sweep_us);
    set(REG_TIMER_ON, 1);
    set(REG_FW_STATE, spec::kReady);
}

void Program::trace(std::uint32_t code, std::uint32_t argument, std::uint32_t queue) {
    const std::uint32_t place =
        spec::kTraceBase + (memory_.records % spec::kTraceRecords * spec::kTraceRecordSize);
    card_->write(place, memory_.time_us);
    card_->write(place + 4, spec::trace_word(code, argument, queue));
    card_->write(spec::kTraceCountAddress, ++memory_.records);
}

std::uint32_t Program::host_state() {
    return reconciler_ ? reconciler_->host_state() : get(REG_HOST_STATE);
}

/// LOP-01 and LOP-02.
std::uint32_t Program::choose(std::uint32_t pending) {
    memory_.runs = (memory_.runs + 1) % spec::kRotatingEvery;
    if (memory_.runs != 0) {
        return static_cast<std::uint32_t>(std::countr_zero(pending));
    }
    memory_.rotated = (memory_.rotated + 1) % kPriorities;
    while ((pending & spec::bit(memory_.rotated)) == 0) {
        memory_.rotated = (memory_.rotated + 1) % kPriorities;
    }
    return memory_.rotated;
}

bool Program::pass() {
    memory_.time_us = get(REG_TIME_US);
    if (reconciler_) {
        reconciler_->begin_pass(memory_.time_us);
    }
    const std::uint32_t pending = get(REG_EV_PENDING) | memory_.software;
    if (pending != 0) {
        serve(choose(pending));
    }
    if (memory_.time_us - memory_.last_sweep_us < spec::kSweepAgeLimitUs) {
        set(REG_WDOG_FEED, 1);
    }
    return pending != 0;
}

void Program::serve(std::uint32_t event) {
    if (event == EVENT_QUEUE) {
        serve_queues();
        return;
    }
    memory_.software &= ~spec::bit(event);
    const bool late = flaw_ == Flaw::late_clear && event == EVENT_CTRL;
    if (!late) {
        set(REG_EV_PENDING, spec::bit(event));
    }
    switch (event) {
        case EVENT_FATAL:
            serve_fatal();
            break;
        case EVENT_HOST:
            memory_.host_state = host_state();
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
            memory_.mailbox = get(REG_MB_STATE);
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
        memory_.sweep_requested = 1;
        memory_.software |= spec::bit(EVENT_TIMER);
    }
    trace(spec::kTraceEventServed, EVENT_FATAL);
}

void Program::serve_queues() {
    std::uint32_t served = get(REG_QUEUE_PENDING);
    if ((memory_.software & spec::bit(EVENT_QUEUE)) != 0) {
        served = (1U << queues_) - 1;
    }
    memory_.software &= ~spec::bit(EVENT_QUEUE);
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
    memory_.link_state = get(REG_LINK_STATE);
    memory_.link_rate = get(REG_LINK_RATE);
    set(REG_HOST_STATUS, memory_.link_state & 1U);
    trace(spec::kTraceEventServed, EVENT_LINK);
}

void Program::serve_command() {
    memory_.slot = get(REG_CC_STATE);
    memory_.number = get(REG_CC_SEQ);
    if (flaw_ == Flaw::late_clear) {
        set(REG_EV_PENDING, spec::bit(EVENT_CTRL));
    }
    const bool full = (memory_.slot & 1U) != 0;
    const bool known = memory_.waits != Step::none && memory_.waiting_number == memory_.number;
    if (!full || known) {
        // A command that waits does so until a TABLE pass, also if its slot is empty.
        return;
    }
    // Another one has taken its place.
    wait_no_more();
    execute(memory_.slot);
}

/// Steps 2 to 6 of the execution.
void Program::execute(std::uint32_t slot) {
    memory_.waiting_number = memory_.number;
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
        memory_.waits = Step::begin;
        return;
    }
    edit();
}

bool Program::validate() {
    const std::uint32_t low = get(REG_FEAT_DRIVER_LOW);
    const std::uint64_t features = (std::uint64_t{get(REG_FEAT_DRIVER_HIGH)} << 32U) | low;
    const auto verdict = reference::judge(command_, features, card_->limits());
    return verdict.ok() || (flaw_ == Flaw::accepted_wrap &&
                            verdict.faults == std::set{reference::Fault::wrapping_count});
}

reference::Settings Program::wanted() const {
    const reference::Settings& before = card_->settings();
    ByteString command = command_;
    if (flaw_ == Flaw::accepted_wrap && command.at(0) == 1 && command.at(1) == 0) {
        command.at(5) &= 0x7FU;
        command.at(6 + (6 * reference::list_counts(command).unicast) + 3) &= 0x7FU;
    }
    reference::Settings wanted = reference::apply(command, before, card_->limits());
    if (flaw_ == Flaw::ignored_vlan && command_.at(0) == 2 && command_.at(1) == 0) {
        std::erase_if(wanted.vlans, [&](std::uint32_t vlan) {
            return vlan >= 2'048 && !before.vlans.contains(vlan);
        });
    }
    if (flaw_ == Flaw::sticky_overflow) {
        wanted.multicast_overflow |= before.multicast_overflow;
    }
    return wanted;
}

/// An unused word of the memory holds 0.
void Program::wait_no_more() {
    memory_.waits = Step::none;
    memory_.waiting_number = 0;
}

void Program::edit() {
    set(REG_TBL_CTL, 1);
    for (const auto& [offset, value] : encode(wanted())) {
        if (card_->active_word(offset) != value) {
            card_->write(SETTINGS_BASE + offset, value);
        }
    }
    set(REG_TBL_CTL, 2);
    const std::uint32_t oldest = get(REG_TBL_OLDEST);
    if (oldest != get(REG_TBL_GEN) && flaw_ != Flaw::early_completion) {
        memory_.waits = Step::complete;
        if (flaw_ == Flaw::cleared_table) {
            set(REG_EV_PENDING, spec::bit(EVENT_TABLE));
        }
        return;
    }
    complete(0);
}

void Program::complete(std::uint32_t status) {
    set(REG_CC_DONE, (memory_.waiting_number & 0xFFFFU) | (status << 16U));
    wait_no_more();
    memory_.slot = 0;
    trace(5, status);
}

void Program::serve_table() {
    const std::uint32_t oldest = get(REG_TBL_OLDEST);
    const bool idle = oldest == get(REG_TBL_GEN);
    memory_.table_idle = idle ? 1 : 0;
    if (idle) {
        continue_command();
    }
    if (reconciler_ && reconciler_->waits_for_table()) {
        reconciler_->reset_step();
        // The handler has read the levels again.
        memory_.table_idle = reconciler_->table_idle().value_or(idle) ? 1 : 0;
    }
}

void Program::continue_command() {
    if (memory_.waits == Step::none) {
        return;
    }
    const std::uint32_t slot = get(REG_CC_STATE);
    const std::uint32_t number = get(REG_CC_SEQ);
    if ((slot & 1U) == 0 || number != memory_.waiting_number) {
        wait_no_more();
    } else if (memory_.waits == Step::begin) {
        command_ = card_->command();
        edit();
    } else {
        complete(0);
    }
}

void Program::serve_timer() {
    const bool due = spec::reached(memory_.time_us, memory_.next_sweep_us);
    if (due || memory_.sweep_requested != 0) {
        sweep();
        memory_.last_sweep_us = memory_.time_us;
        memory_.sweep_requested = 0;
        memory_.next_sweep_us += due ? spec::kSweepPeriodUs : 0;
    }
    std::uint32_t next = memory_.next_sweep_us;
    if (reconciler_) {
        if (const std::uint32_t queues = reconciler_->due_queues(); queues != 0) {
            reconciler_->call(queues, false);
        }
        const std::uint32_t deadline = reconciler_->deadline().value_or(next);
        next = deadline - memory_.time_us < next - memory_.time_us ? deadline : next;
    }
    set(REG_TIMER_CMP, flaw_ == Flaw::hurried_timer ? memory_.time_us + 100 : next);
    set(REG_TIMER_ON, 1);
}

/// LOP-05.
void Program::compare(std::uint32_t event, bool differs) {
    if (differs && (get(REG_EV_PENDING) & spec::bit(event)) == 0) {
        memory_.software |= spec::bit(event);
    }
}

void Program::sweep() {
    compare(EVENT_FATAL, get(REG_ERR_STICKY) != 0);
    compare(EVENT_HOST, host_state() != memory_.host_state);
    if (reconciler_) {
        memory_.software |= reconciler_->sweep() ? spec::bit(EVENT_QUEUE) : 0;
    }
    for (std::uint32_t queue = 0; !reconciler_ && queue < queues_; ++queue) {
        // Both levels stay 0 in stage 2.
        (void)card_->read(spec::queue_reg(queue, REG_Q_STATE));
        (void)card_->read(spec::queue_reg(queue, REG_Q_HOST));
    }
    const bool slot_differs = get(REG_CC_STATE) != memory_.slot;
    const bool number_differs = get(REG_CC_SEQ) != memory_.number;
    if (flaw_ == Flaw::forgotten_command || flaw_ == Flaw::late_clear) {
        (void)get(REG_EV_PENDING);
    } else {
        compare(EVENT_CTRL, slot_differs || number_differs);
    }
    const std::uint32_t oldest = get(REG_TBL_OLDEST);
    const bool idle = oldest == get(REG_TBL_GEN);
    const bool waits =
        memory_.waits != Step::none || (reconciler_ && reconciler_->waits_for_table());
    if (flaw_ != Flaw::cleared_table) {
        compare(EVENT_TABLE, idle != (!waits && memory_.table_idle != 0));
    }
    compare(EVENT_MBOX, get(REG_MB_STATE) != memory_.mailbox);
    const bool state_differs = get(REG_LINK_STATE) != memory_.link_state;
    const bool rate_differs = get(REG_LINK_RATE) != memory_.link_rate;
    compare(EVENT_LINK, state_differs || rate_differs);
}

/// Both halves as one machine.
class StandIn final : public StandInMachine {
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
    [[nodiscard]] std::uint64_t next_due_ns() const override {
        return waiting_ ? card_.next_due_ns() : card_.now_ns();
    }
    [[nodiscard]] std::unique_ptr<Snapshot> save() const override {
        auto saved = std::make_unique<Saved>();
        saved->card = card_.save();
        saved->memory = program_.memory();
        saved->started = started_;
        saved->waiting = waiting_;
        return saved;
    }
    void restore(const Snapshot& snapshot) override {
        const auto& saved = dynamic_cast<const Saved&>(snapshot);
        card_.restore(*saved.card);
        program_.memory() = saved.memory;
        started_ = saved.started;
        waiting_ = saved.waiting;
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

    /// What the real firmware has behind firmware_state().
    [[nodiscard]] FirmwareMemory& memory() override { return program_.memory(); }

  private:
    struct Saved final : Snapshot {
        std::unique_ptr<const StandInCard::Saved> card;
        FirmwareMemory memory;
        bool started = false;
        bool waiting = false;
    };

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

std::unique_ptr<StandInMachine> make_stand_in(Profile profile, const PowerOn& options,
                                              Observer& observer, Scheduler& scheduler, Flaw flaw,
                                              Scope scope) {
    return std::make_unique<StandIn>(profile, options, observer, scheduler, flaw, scope);
}

}  // namespace nic::random
