#include "machine.hpp"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <ranges>
#include <span>

#include "card.hpp"
#include "host/checks/spec.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"
#include "program.hpp"

namespace rehearsal {
namespace {

constexpr std::uint64_t kLongestStepNs = 1'000'000;

/// The calls of the test bench.
template <typename Base>
class WithCard : public Base {
  public:
    WithCard(nic::Profile profile, const nic::PowerOn& options, nic::Observer& observer,
             const Habits& habits)
        : card_{profile, options, observer, habits} {}

    [[nodiscard]] std::uint64_t now_ns() const override { return card_.now_ns(); }
    void set_link(bool up, std::uint32_t rate_kbit) override { card_.set_link(up, rate_kbit); }
    void set_host_enable(std::uint32_t queue, bool enabled) override {
        card_.set_host_enable(queue, enabled);
    }
    void set_driver_ok(std::uint64_t negotiated_features) override {
        card_.set_driver_ok(negotiated_features);
    }
    void request_reset() override { card_.request_reset(); }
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
    void close() override { card_.mark(nic::Observed::closed); }
    void set_memory(std::span<const nic::GuestRegion> regions) override {
        card_.engine().set_memory(regions);
    }
    void set_ring(std::uint32_t queue, const nic::RingSetup& ring) override {
        card_.engine().set_ring(queue, ring);
    }
    void ring_doorbell(std::uint32_t queue) override { card_.engine().ring_doorbell(queue); }
    [[nodiscard]] std::uint16_t next_fetch(std::uint32_t queue) const override {
        return card_.engine().next_fetch(queue);
    }
    [[nodiscard]] std::uint32_t peek(std::uint32_t offset) const override {
        return card_.peek(offset);
    }
    void finish_dma(std::uint64_t chain, nic::DmaStep step) override {
        card_.engine().finish_dma(chain, step);
        // It ends now, so before the access that follows at this time.
        if (!card_.has("completion behind the access")) {
            card_.settle();
        }
        card_.engine().finished_dma();
    }
    void expire_coalescing(std::uint32_t queue) override {
        card_.engine().expire_coalescing(queue);
        if (!card_.engine().expires_later()) {
            card_.settle();
        }
    }

  protected:
    [[nodiscard]] Card& card() { return card_; }
    [[nodiscard]] const Card& card() const { return card_; }

  private:
    Card card_;
};

class Device final : public WithCard<nic::Device> {
  public:
    Device(nic::Profile profile, const nic::PowerOn& options, nic::Observer& observer,
           const Habits& habits)
        : WithCard{profile, options, observer, habits} {
        card().power_on();
    }

    [[nodiscard]] std::uint32_t read(std::uint32_t address) override {
        try {
            return card().read(address);
        } catch (const Restarted&) {
            (void)card().take_restart();
            return 0;
        }
    }
    void write(std::uint32_t address, std::uint32_t value) override {
        try {
            card().write(address, value);
        } catch (const Restarted&) {
            (void)card().take_restart();
        }
    }
    void run_until(std::uint64_t time_ns) override { card().pass_time_until(time_ns); }
};

class Machine final : public WithCard<nic::Machine> {
  public:
    Machine(nic::Profile profile, const nic::PowerOn& options, nic::Observer& observer,
            nic::Scheduler& scheduler, const Habits& habits)
        : WithCard{profile, options, observer, habits},
          program_{card(), habits},
          stands_still_{habits.defect == "R-06"} {
        card().watch(scheduler, *this);
        card().power_on();
    }

    void run_pass() override {
        if (waits_) {
            sleep_until(Card::kNever);
        }
        run();
    }
    void run_until(std::uint64_t time_ns) override {
        while (now_ns() < time_ns) {
            if (waits_ && stands_still_ && stops()) {
                return;
            }
            if (waits_ && !sleep_until(time_ns)) {
                return;
            }
            run();
        }
    }

    [[nodiscard]] std::uint64_t next_due_ns() const override {
        return waits_ ? card().next_due_ns() : now_ns();
    }

  private:
    /// Whether a queue is STOPPING.
    [[nodiscard]] bool stops() const {
        return std::ranges::any_of(
            std::views::iota(0U, card().numbers().queues()), [&](std::uint32_t queue) {
                return card().peek(REG_QUEUE_BASE + (queue * REG_QUEUE_STRIDE) + REG_Q_STATE) ==
                       nic::checks::spec::kStopping;
            });
    }
    /// Whether an event ended the wait before this time.
    bool sleep_until(std::uint64_t time_ns) {
        if (note_restart()) {
            return true;
        }
        if (card().events() == 0) {
            card().sleep_until(time_ns);
        }
        if (note_restart()) {
            return true;
        }
        if (card().events() == 0) {
            return false;
        }
        card().mark(nic::Observed::wait_end);
        waits_ = false;
        return true;
    }
    /// A restart ends a wait without a mark.
    bool note_restart() {
        if (!card().take_restart()) {
            return false;
        }
        starting_ = true;
        waits_ = false;
        return true;
    }
    void run() {
        (void)note_restart();
        try {
            if (starting_) {
                starting_ = false;
                program_.start();
                return;
            }
            card().mark(nic::Observed::pass_begin);
            program_.pass();
            card().mark(nic::Observed::pass_end);
        } catch (const Restarted&) {
            (void)card().take_restart();
            starting_ = true;
            return;
        }
        if (program_.last_pass_was_idle()) {
            card().mark(nic::Observed::wait_begin);
            waits_ = true;
        }
    }

    Program program_;
    bool stands_still_;  ///< The planted defect of the bench.
    bool starting_ = true;
    bool waits_ = false;
};

/// BEH-05: the machine follows a clock in steps, and a long lag is cut.
class GuestClock final : public nic::GuestClock {
  public:
    GuestClock(nic::Machine& machine, std::uint64_t now_ns, std::uint64_t longest_step_ns)
        : machine_{machine},
          longest_step_ns_{longest_step_ns},
          seen_ns_{now_ns},
          target_ns_{machine.now_ns()} {}

    std::uint64_t follow(std::uint64_t now_ns) override {
        target_ns_ += now_ns - seen_ns_;
        seen_ns_ = now_ns;
        // The accesses of the firmware can be ahead of the clock.
        const std::uint64_t lag_ns = target_ns_ - std::min(target_ns_, machine_.now_ns());
        const std::uint64_t cut_ns = lag_ns - std::min(lag_ns, kLongestLagNs);
        target_ns_ -= cut_ns;
        while (machine_.now_ns() < target_ns_) {
            machine_.run_until(std::min(target_ns_, machine_.now_ns() + longest_step_ns_));
        }
        return cut_ns;
    }
    [[nodiscard]] std::uint64_t wake_ns() const override {
        const std::uint64_t ahead_ns = machine_.now_ns() - std::min(machine_.now_ns(), target_ns_);
        return seen_ns_ + ahead_ns + kLongestStepNs;
    }

  private:
    static constexpr std::uint64_t kLongestLagNs = 100'000'000;

    nic::Machine& machine_;
    std::uint64_t longest_step_ns_;
    std::uint64_t seen_ns_;    ///< The last time of the caller.
    std::uint64_t target_ns_;  ///< The virtual time that belongs to it.
};

}  // namespace

std::unique_ptr<nic::GuestClock> make_guest_clock(nic::Machine& machine, std::uint64_t now_ns,
                                                  const Habits& habits) {
    const std::uint64_t longest_step_ns = habits.defect == "M-67" ? 100'000'000 : kLongestStepNs;
    return std::make_unique<GuestClock>(machine, now_ns, longest_step_ns);
}

std::unique_ptr<nic::Machine> make_machine(nic::Profile profile, const nic::PowerOn& options,
                                           nic::Observer& observer, nic::Scheduler& scheduler,
                                           const Habits& habits) {
    return std::make_unique<Machine>(profile, options, observer, scheduler, habits);
}

std::unique_ptr<nic::Device> make_device(nic::Profile profile, const nic::PowerOn& options,
                                         nic::Observer& observer, const Habits& habits) {
    return std::make_unique<Device>(profile, options, observer, habits);
}

}  // namespace rehearsal
