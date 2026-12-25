#pragma once

#include <cstdint>
#include <optional>
#include <span>

#include "interface/observation.hpp"
#include "interface/testbench.hpp"
#include "model/state.hpp"

namespace nic {

/// The device of docs/spec/device-interface.md, as far as stage 1 has it. It
/// owns time, events and CPU starts, and records what happens. It never repairs
/// or explains what the firmware does.
///
/// A copy continues exactly like the original and reports to the same observer.
class Hardware {
  public:
    /// Powers the device on, which ends with the first CPU start.
    Hardware(Profile profile, const PowerOn& options, Observer& observer);

    [[nodiscard]] std::uint64_t now_ns() const { return state_.now_ns; }

    /// When the next event falls due by itself, or the largest time if there is
    /// none. It is now if the event is due and not applied yet.
    [[nodiscard]] std::uint64_t next_due_ns() const;
    /// Applies what falls due before `time_ns`, each at its own time. What is due
    /// exactly then waits for settle(), so that a host write can come first.
    void advance_to(std::uint64_t time_ns);
    /// Applies what is due now.
    void settle();

    /// One access of the CPU, which takes 100 ns.
    void access(Access& access);

    // The calls of Stimulus.
    void set_link(bool up, std::uint32_t rate_kbit);
    void set_host_enable(std::uint32_t queue, bool enabled);
    void set_driver_ok(std::uint64_t negotiated_features);
    void request_reset();
    void post_command(std::span<const std::uint8_t> bytes);
    void post_request(std::span<const std::uint8_t> bytes);
    void hold_old_generation(bool on);
    void set_misuse(std::uint32_t bits);
    void raise_event(std::uint32_t event);
    void raise_queue(std::uint32_t queue);
    void lose_next(std::uint32_t event);
    void restart_cpu(std::uint32_t cause);

    void close();
    /// Illegal use of the device, or of the test interface if there is no address.
    void fault(std::uint32_t address = 0);

  private:
    /// What power-on fixes.
    struct Fixed {
        std::uint32_t hw_id = 0;
        std::uint32_t hw_caps = 0;
        std::uint32_t queue_count = 0;
        std::uint32_t first_time_us = 0;
    };

    [[nodiscard]] std::uint32_t time_us() const;
    [[nodiscard]] std::uint32_t ev_pending() const;
    [[nodiscard]] std::uint32_t all_queues() const;
    [[nodiscard]] std::uint32_t oldest_generation() const;

    // Nothing if the register does not exist, or not for this kind of access.
    [[nodiscard]] std::optional<std::uint32_t> load(std::uint32_t address) const;
    [[nodiscard]] std::optional<std::uint32_t> load_register(std::uint32_t offset) const;
    [[nodiscard]] std::optional<std::uint32_t> load_queue_register(std::uint32_t offset) const;
    // False in the same cases.
    [[nodiscard]] bool store(std::uint32_t address, std::uint32_t value);
    [[nodiscard]] bool store_register(std::uint32_t offset, std::uint32_t value);
    void take_effect(Access& access);
    void clear_misuse(std::uint32_t bits);

    [[nodiscard]] bool timer_reached() const;
    void fire_timer_if_reached();
    void start_cpu(std::uint32_t cause);

    void level_changed(std::uint32_t event);
    void queue_level_changed(std::uint32_t queue);
    [[nodiscard]] bool loses(std::uint32_t event);

    void record(Observed kind, std::uint32_t address = 0, std::uint32_t value = 0);
    void record_register(Observed kind, std::uint32_t offset, std::uint32_t value);

    Fixed fixed_;
    State state_;
    Observer* observer_;
};

}  // namespace nic
