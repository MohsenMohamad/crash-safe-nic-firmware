#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <span>

#include "adapter/split_ring.hpp"
#include "interface/observation.hpp"
#include "interface/testbench.hpp"
#include "model/settings.hpp"
#include "model/state.hpp"
#include "model/virtqueue.hpp"

namespace nic {

/// The device of docs/spec/device-interface.md, as far as it is built. It
/// owns time, events and CPU starts, and records what happens. It never repairs
/// or explains what the firmware does.
///
/// A copy continues exactly like the original and reports to the same observer. The guest
/// memory is the host's, so both use the same.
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
    /// Lets the next frame that is due now arrive, with everything that this ends at once.
    /// False if there is none.
    bool start_next_frame();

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
    void ring_doorbell(std::uint32_t queue);
    [[nodiscard]] std::uint16_t next_fetch(std::uint32_t queue) const;
    [[nodiscard]] std::uint32_t peek(std::uint32_t offset) const;
    void finish_dma(std::uint64_t chain, DmaStep step);
    void expire_coalescing(std::uint32_t queue);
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

    /// Everything that changes, for a copy that restore() takes back.
    [[nodiscard]] const State& state() const { return state_; }
    /// Goes on from `state`, which was a state of this device. Only the record does not go
    /// back, so its numbers have no gap.
    void restore(const State& state);
    [[nodiscard]] bool closed() const { return state_.closed; }

  private:
    /// What power-on fixes.
    struct Fixed {
        std::uint32_t hw_id = 0;
        std::uint32_t hw_caps = 0;
        Sizes sizes;
        std::uint32_t queue_count = 0;
        std::uint32_t ring_entries = 0;     ///< The largest ring.
        std::uint32_t transmit_places = 0;  ///< Chains of a TX queue in flight.
        std::uint32_t first_time_us = 0;
    };

    /// The limits of COA-02. The first one that the waiting chains reach decides.
    struct Coalescing {
        std::uint32_t chains = 0;
        std::uint64_t time_ns = 0;  ///< Since the first of them was used.
    };

    [[nodiscard]] std::uint32_t time_us() const;
    [[nodiscard]] std::uint32_t ev_pending() const;
    [[nodiscard]] std::uint32_t all_queues() const;
    [[nodiscard]] std::uint32_t oldest_generation() const;

    // Nothing if the register does not exist, or not for this kind of access.
    [[nodiscard]] std::optional<std::uint32_t> load(std::uint32_t address) const;
    [[nodiscard]] std::optional<std::uint32_t> load_register(std::uint32_t offset) const;
    [[nodiscard]] std::optional<std::uint32_t> load_queue_register(std::uint32_t queue,
                                                                   std::uint32_t offset) const;
    [[nodiscard]] std::optional<std::uint32_t> load_setting(std::uint32_t offset) const;
    [[nodiscard]] std::uint32_t load_command(std::uint32_t offset) const;
    // False in the same cases.
    [[nodiscard]] bool store(std::uint32_t address, std::uint32_t value);
    [[nodiscard]] bool store_register(std::uint32_t offset, std::uint32_t value);
    [[nodiscard]] bool store_queue_register(std::uint32_t queue, std::uint32_t offset,
                                            std::uint32_t value);
    [[nodiscard]] bool store_setting(std::uint32_t offset, std::uint32_t value);
    void take_effect(Access& access);
    void note_read(std::uint32_t address, std::uint32_t value);
    void change_misuse(std::uint32_t err_sticky);
    void finish_reset();
    void show_status(std::uint32_t status);

    [[nodiscard]] Bank& shadow() { return state_.banks.at(1 - state_.active_bank); }
    void control_table(std::uint32_t command);
    [[nodiscard]] bool slot_full() const;
    void fill_slot(std::span<const std::uint8_t> bytes, bool truncated);
    void empty_slot();
    void finish_command(std::uint32_t value);
    void end_classifications();
    void release_generation(std::uint32_t bank);
    void oldest_generation_moved(std::uint32_t before);
    void count(Counter counter);

    // Queues, in queues.cpp.
    [[nodiscard]] std::uint32_t control_queue() const { return fixed_.queue_count - 1; }
    [[nodiscard]] bool is_receive(std::uint32_t queue) const {
        return queue % 2 == 0 && queue != control_queue();
    }
    [[nodiscard]] bool host_enabled(std::uint32_t queue) const;
    [[nodiscard]] bool may_fetch(std::uint32_t queue) const;
    [[nodiscard]] std::optional<RingParts> present_ring(std::uint32_t queue) const;
    [[nodiscard]] std::uint32_t queue_age_us(const VirtQueue& queue) const;
    void command_queue(std::uint32_t queue, std::uint32_t command);
    [[nodiscard]] std::uint32_t explain_refusal(const VirtQueue& queue,
                                                std::uint32_t command) const;
    void start_queue(std::uint32_t queue);
    void enter_run(std::uint32_t queue);
    void begin_stop(std::uint32_t queue, QueueState state);
    void abort_queue(std::uint32_t queue);
    void force_queue(std::uint32_t queue);
    void finish_stop(std::uint32_t queue);
    void halt_queue(std::uint32_t queue);
    void fail_queue(std::uint32_t queue, RingError cause);
    [[nodiscard]] std::expected<std::optional<CheckedChain>, RingError> next_chain(
        std::uint32_t queue);
    [[nodiscard]] bool has_needed_bytes(std::uint32_t queue, const CheckedChain& chain) const;
    void look(std::uint32_t queue);
    void limit(std::uint32_t queue, CheckedChain& chain);
    void release_held_chains();
    [[nodiscard]] std::uint64_t next_release_ns() const;

    // Fetched chains, in chains.cpp.
    [[nodiscard]] FetchedChain* fetch(std::uint32_t queue, const CheckedChain& chain);
    void fetch_frame(std::uint32_t queue, const CheckedChain& chain,
                     std::optional<std::uint32_t> frame_bytes);
    void fetch_command(const CheckedChain& chain);
    void deliver(const ClassifiedFrame& frame);
    void drop(const ReceivedFrame& frame, Counter reason);
    void begin_operation(std::uint32_t queue, FetchedChain& chain, DmaStep step);
    void end_operation(std::uint32_t queue, FetchedChain& chain, DmaStep step);
    void end_operations(std::uint32_t queue);
    void finish_data(std::uint32_t queue, FetchedChain& chain);
    void write_buffers(std::uint32_t queue, FetchedChain& chain,
                       std::span<const std::uint8_t> bytes);
    void pass_frames(std::uint32_t queue);
    [[nodiscard]] const FetchedChain* find_frame(std::uint32_t queue, Work work) const;
    [[nodiscard]] std::optional<std::uint32_t> next_sender() const;
    void send_next_frame();
    void end_transmission();
    void pass_command();
    void finish_control_chain(std::uint8_t status);
    void give_up_command();
    void finish_work(std::uint32_t queue, FetchedChain& chain);
    void end_first_chain(std::uint32_t queue);
    void count_chain(std::uint32_t queue, const FetchedChain& chain);

    // Notifications of used chains, in coalescing.cpp.
    [[nodiscard]] Coalescing coalescing(std::uint32_t queue) const;
    [[nodiscard]] std::uint64_t notification_due_ns(std::uint32_t queue) const;
    [[nodiscard]] std::uint64_t next_notification_ns() const;
    void count_used_chain(std::uint32_t queue, const RingParts& ring);
    void report_due_chains();
    void report_before_halt(std::uint32_t queue, const std::optional<RingParts>& ring);
    void report_used_chains(std::uint32_t queue, const std::optional<RingParts>& ring);

    // Chains that are given up, in discard.cpp.
    void discard(std::uint32_t queue, const FetchedChain& chain);
    void discard_idle_chains(std::uint32_t queue);
    void discard_all_chains(std::uint32_t queue);
    void fence(std::uint32_t queue, const FetchedChain& chain);
    [[nodiscard]] bool finish_fenced(std::uint64_t chain, DmaStep step);
    void end_fenced_operations();

    [[nodiscard]] std::uint64_t next_completion_ns() const;
    [[nodiscard]] bool work_waiting() const;
    void complete();

    [[nodiscard]] bool timer_reached() const;
    void fire_timer_if_reached();
    void start_cpu(std::uint32_t cause);
    void feed_watchdog();

    void level_changed(std::uint32_t event);
    void queue_level_changed(std::uint32_t queue);
    [[nodiscard]] bool loses(std::uint32_t event);

    void record(Observed kind, std::uint32_t address = 0, std::uint32_t value = 0,
                std::uint64_t guest = 0) const;
    void record_register(Observed kind, std::uint32_t offset, std::uint32_t value) const;

    Fixed fixed_;
    State state_;
    Observer* observer_;
    DmaTiming* timing_;
    Wire* wire_;
};

}  // namespace nic
