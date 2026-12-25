#include "machine.hpp"

#include <cstdint>
#include <memory>
#include <span>

#include "card.hpp"
#include "interface/observation.hpp"
#include "interface/testbench.hpp"
#include "program.hpp"

namespace rehearsal {
namespace {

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

  protected:
    [[nodiscard]] Card& card() { return card_; }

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
        : WithCard{profile, options, observer, habits}, program_{card(), habits} {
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
            if (waits_ && !sleep_until(time_ns)) {
                return;
            }
            run();
        }
    }

  private:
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
    bool starting_ = true;
    bool waits_ = false;
};

}  // namespace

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
