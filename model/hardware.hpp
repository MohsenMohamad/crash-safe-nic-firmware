#pragma once

#include <cstdint>
#include <optional>
#include <span>

#include "adapter/split_ring.hpp"
#include "interface/observation.hpp"
#include "interface/testbench.hpp"
#include "model/settings.hpp"
#include "model/state.hpp"

namespace nic {

/// The device of docs/spec/device-interface.md, as far as it is built. It
/// owns time, events and CPU starts, and records what happens. It never repairs
/// or explains what the firmware does.
///
/// A copy continues exactly like the original and reports to the same observer.
class Hardware {
  public:
    /// Powers the device on, which ends with the first CPU start.
    Hardware(Profile profile, const PowerOn& options, Observer& observer);

    [[nodiscard]] std::uint64_t now_ns() const { return state_.now_ns; }
    [[nodiscard]] Cpu cpu() const { return state_.cpu; }
    [[nodiscard]] bool event_pending() const { return ev_pending() != 0; }

    /// When the next event falls due by itself. The watchdog always runs, so
    /// there is one. It is now if the event is due and not applied yet.
    [[nodiscard]] std::uint64_t next_due_ns() const;
    /// Applies what falls due before `time_ns`, each at its own time. What is due
    /// exactly then waits for settle(), so that a host write can come first.
    void advance_to(std::uint64_t time_ns);
    /// Applies what is due now, except arrivals: they come after an access or a pass
    /// at this time.
    void settle();
    /// Lets the frames that are due now arrive.
    void start_frames();

    /// One access of the CPU, in the order that Scheduler documents. False if a
    /// CPU restart came before it, so that it did not happen.
    [[nodiscard]] bool access(Access& access, Scheduler& scheduler, Stimulus& stimulus);

    // The calls of Stimulus.
    void set_link(bool up, std::uint32_t rate_kbit);
    void set_host_enable(std::uint32_t queue, bool enabled);
    void set_driver_ok(std::uint64_t negotiated_features);
    void request_reset();
    void post_command(std::span<const std::uint8_t> bytes);
    void post_request(std::span<const std::uint8_t> bytes);
    std::uint64_t receive(std::span<const std::uint8_t> bytes, std::uint64_t arrival_ns,
                          std::uint64_t classify_ns);
    void read_config();
    [[nodiscard]] std::uint32_t active_word(std::uint32_t offset) const;
    void set_memory(std::span<const GuestRegion> regions);
    void set_ring(std::uint32_t queue, const RingSetup& ring);
    void ring_doorbell(std::uint32_t queue) const;
    [[nodiscard]] std::uint16_t next_fetch(std::uint32_t queue) const;
    [[nodiscard]] std::uint32_t peek(std::uint32_t offset) const;
    void hold_old_generation(bool on);
    void set_misuse(std::uint32_t bits);
    void raise_event(std::uint32_t event);
    void raise_queue(std::uint32_t queue);
    void lose_next(std::uint32_t event);
    void restart_cpu(std::uint32_t cause);

    // What the machine reports about its CPU.
    void begin_start_sequence();
    void begin_pass();
    void end_pass();
    void begin_wait();
    void end_wait();

    void close();
    /// Illegal use of the device, or of the test interface if there is no address.
    void fault(std::uint32_t address = 0) const;

  private:
    /// What power-on fixes.
    struct Fixed {
        std::uint32_t hw_id = 0;
        std::uint32_t hw_caps = 0;
        Sizes sizes;
        std::uint32_t queue_count = 0;
        std::uint32_t ring_entries = 0;  ///< The largest ring.
        std::uint32_t first_time_us = 0;
    };

    [[nodiscard]] std::uint32_t time_us() const;
    [[nodiscard]] std::uint32_t ev_pending() const;
    [[nodiscard]] std::uint32_t all_queues() const;
    [[nodiscard]] std::uint32_t oldest_generation() const;
    [[nodiscard]] bool host_enabled(std::uint32_t queue) const;

    // Nothing if the register does not exist, or not for this kind of access.
    [[nodiscard]] std::optional<std::uint32_t> load(std::uint32_t address) const;
    [[nodiscard]] std::optional<std::uint32_t> load_register(std::uint32_t offset) const;
    [[nodiscard]] std::optional<std::uint32_t> load_queue_register(std::uint32_t offset) const;
    [[nodiscard]] std::optional<std::uint32_t> load_setting(std::uint32_t offset) const;
    [[nodiscard]] std::uint32_t load_command(std::uint32_t offset) const;
    // False in the same cases.
    [[nodiscard]] bool store(std::uint32_t address, std::uint32_t value);
    [[nodiscard]] bool store_register(std::uint32_t offset, std::uint32_t value);
    [[nodiscard]] bool store_setting(std::uint32_t offset, std::uint32_t value);
    void take_effect(Access& access);
    void change_misuse(std::uint32_t err_sticky);

    [[nodiscard]] Bank& shadow() { return state_.banks.at(1 - state_.active_bank); }
    void control_table(std::uint32_t command);
    void finish_command(std::uint32_t value);
    void end_classifications();
    void oldest_generation_moved(std::uint32_t before);

    [[nodiscard]] bool timer_reached() const;
    void fire_timer_if_reached();
    void start_cpu(std::uint32_t cause);
    void feed_watchdog();

    void level_changed(std::uint32_t event);
    void queue_level_changed(std::uint32_t queue);
    [[nodiscard]] bool loses(std::uint32_t event);

    void record(Observed kind, std::uint32_t address = 0, std::uint32_t value = 0) const;
    void record_register(Observed kind, std::uint32_t offset, std::uint32_t value) const;

    Fixed fixed_;
    State state_;
    Observer* observer_;
};

}  // namespace nic
