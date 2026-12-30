#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <random>
#include <span>
#include <string_view>
#include <vector>

#include "engine.hpp"
#include "host/checks/spec.hpp"
#include "host/reference/classifier.hpp"
#include "host/reference/settings.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"

/// A card and a firmware made of the rules of docs/spec, for the tests of the checks
/// and for a rehearsal of the rows. They stand in for the real ones, which their authors
/// write without seeing this. They take shortcuts through host/reference, so they show
/// that rows and checks fit together, and not that the reference model is right.
namespace rehearsal {

/// The words of a bank that holds these settings. Words that are no setting are 0.
[[nodiscard]] std::vector<std::uint32_t> encode(const nic::reference::Settings& settings);

/// The CPU has restarted, so the firmware stops where it is.
struct Restarted {};

/// The bits of a settings word that the table of docs/spec/device-interface.md does not
/// name. A device reads them as 0.
[[nodiscard]] std::uint32_t reserved_bits(std::uint32_t offset);

class Card final : private Surroundings {
  public:
    using Settings = nic::reference::Settings;
    static constexpr std::uint64_t kNever = std::numeric_limits<std::uint64_t>::max();

    Card(nic::Profile profile, const nic::PowerOn& options, nic::Observer& observer,
         const Habits& habits);

    /// Around each access. `stimulus` is the object that they get.
    void watch(nic::Scheduler& scheduler, nic::Stimulus& stimulus);
    /// Power-on. Call it once, after `watch`.
    void power_on() { start_cpu(0); }

    // Calls of the test bench.
    [[nodiscard]] std::uint64_t now_ns() const override { return now_ns_; }
    void set_link(bool up, std::uint32_t rate_kbit);
    void set_host_enable(std::uint32_t queue, bool enabled);
    void set_driver_ok(std::uint64_t features);
    void request_reset();
    void post_command(std::span<const std::uint8_t> bytes);
    void post_request(std::span<const std::uint8_t> bytes);
    std::uint64_t receive(std::span<const std::uint8_t> bytes, std::uint64_t arrival_ns,
                          std::uint64_t classify_ns);
    void read_config();
    [[nodiscard]] std::uint32_t active_word(std::uint32_t offset) const;
    void hold_old_generation(bool on);
    void set_misuse(std::uint32_t bits);
    void raise_event(std::uint32_t event);
    void raise_queue(std::uint32_t queue);
    void lose_next(std::uint32_t event);
    void restart_cpu(std::uint32_t cause);
    /// Memory, rings, doorbells and the end of an operation go straight to the queues.
    [[nodiscard]] Engine& engine() { return engine_; }
    [[nodiscard]] const Engine& engine() const { return engine_; }
    [[nodiscard]] std::uint32_t peek(std::uint32_t offset) const {
        const std::uint32_t value = value_of(REGISTER_BASE + offset).value_or(0);
        return habits_.answer ? habits_.answer(offset, value) : value;
    }
    /// The time of what is due next, now if an event is pending.
    [[nodiscard]] std::uint64_t next_due_ns() const {
        return events() != 0 ? now_ns_ : next_due(true).time_ns;
    }

    // Accesses of the CPU. A firmware gets Restarted if the CPU starts again.
    std::uint32_t read(std::uint32_t address);
    void write(std::uint32_t address, std::uint32_t value);
    /// Whether the CPU has started since the last call.
    [[nodiscard]] bool take_restart();

    // Time without accesses.
    /// Applies what is due before `time_ns` and stops early if an event is pending.
    void sleep_until(std::uint64_t time_ns);
    /// Applies what is due before `time_ns`.
    void pass_time_until(std::uint64_t time_ns);
    /// Applies what is due at this moment, except arrivals.
    void settle();
    /// Applies arrivals of this moment, too.
    void settle_with_arrivals();
    [[nodiscard]] std::uint32_t events() const { return events_ | (queues_ != 0 ? 4U : 0U); }

    void mark(nic::Observed kind) { record(kind, 0, 0); }

    // For the firmware, which leaves out the work of a parser.
    [[nodiscard]] const std::vector<std::uint8_t>& command() const { return command_; }
    [[nodiscard]] const nic::checks::spec::Numbers& numbers() const { return numbers_; }
    [[nodiscard]] bool has(std::string_view defect) const { return habits_.defect == defect; }

  private:
    struct Frame {
        std::uint32_t number = 0;
        std::vector<std::uint8_t> bytes;
        std::uint64_t arrival_ns = 0;
        std::uint64_t end_ns = 0;
        bool begun = false;
        std::uint32_t generation = 0;
        nic::reference::Conditions conditions;
        std::vector<std::uint32_t> bank;
        /// Classified. It stays until its chain has ended.
        bool ended = false;
    };

    void record(nic::Observed kind, std::uint32_t address, std::uint32_t value,
                std::uint64_t guest) override;
    void record(nic::Observed kind, std::uint32_t address, std::uint32_t value) {
        record(kind, address, value, 0);
    }
    [[nodiscard]] bool link_up() const override { return link_ == 1; }
    [[nodiscard]] std::uint32_t link_rate() const override { return rate_; }
    [[nodiscard]] bool reset_requested() const override { return (host_state_ & 1U) != 0; }
    [[nodiscard]] nic::reference::Coalescing coalescing(std::uint32_t queue) const override;
    void queue_changed(std::uint32_t queue, const std::vector<Level>& levels) override {
        changed(EVENT_QUEUE, levels, queue);
    }
    void fill_slot(std::span<const std::uint8_t> bytes) override { post_command(bytes); }
    void release(std::uint32_t frame) override;
    void impossible() { record(nic::Observed::fault, 0, 0); }
    void set_bit(std::uint32_t event, std::optional<std::uint32_t> queue = {});
    void changed(std::uint32_t event, const std::vector<Level>& levels,
                 std::optional<std::uint32_t> queue = {});
    void start_cpu(std::uint32_t cause);
    void access(const nic::Access& access, const std::function<std::uint32_t()>& effect);

    [[nodiscard]] std::optional<std::uint32_t> value_of(std::uint32_t address) const;
    [[nodiscard]] std::optional<std::uint32_t> queue_value(std::uint32_t offset) const;
    /// Whether the address can be written.
    bool store(std::uint32_t address, std::uint32_t value);
    bool store_queue(std::uint32_t offset, std::uint32_t value);
    [[nodiscard]] bool is_legal(std::uint32_t queue, std::uint32_t command) const;
    void command_queue(std::uint32_t queue, std::uint32_t value);
    bool store_settings(std::uint32_t offset, std::uint32_t value);
    void control_table(std::uint32_t value);
    void complete(std::uint32_t value);
    void complete_reset();
    void misuse(std::uint32_t bit);
    void clear_misuse(std::uint32_t bits);
    void arm();

    [[nodiscard]] std::uint32_t oldest() const;
    void begin_frame(Frame& frame);
    void end_frame(std::uint32_t number);
    [[nodiscard]] std::vector<std::uint8_t> misread(std::vector<std::uint8_t> bytes,
                                                    const Settings& settings) const;
    [[nodiscard]] std::uint32_t outcome_of(const Frame& frame) const;
    /// The next thing that is due by itself, in the order of BEH-01.
    struct Due {
        std::uint64_t time_ns = kNever;
        std::uint32_t order = 0;
        std::uint32_t frame = 0;
        Engine::Due of_queues = {};
    };
    [[nodiscard]] Due next_due(bool arrivals) const;
    void apply(const Due& due);

    nic::checks::spec::Numbers numbers_;
    std::uint32_t first_time_us_;
    std::uint32_t capabilities_;
    std::uint32_t identity_;
    nic::Observer* observer_;
    nic::Scheduler* scheduler_ = nullptr;
    nic::Stimulus* stimulus_ = nullptr;
    Habits habits_;
    std::mt19937_64 random_;

    std::uint64_t entries_ = 0;
    std::uint64_t now_ns_ = 0;
    bool restarted_ = false;

    std::uint32_t events_ = 0;
    std::uint32_t queues_ = 0;
    std::uint32_t lose_ = 0;
    std::uint32_t cause_ = 0;
    std::uint32_t starts_ = 0;
    std::uint32_t compare_ = 0;
    std::uint64_t timer_ns_ = kNever;
    std::uint64_t watchdog_ns_ = kNever;
    std::uint32_t state_ = 0;
    std::uint32_t misuse_ = 0;
    std::uint32_t host_state_ = 0;
    /// The firmware has not read HOST_STATE since the request of a reset.
    bool reset_unseen_ = false;
    bool reset_asked_ = false;  ///< At least once since power-on.
    bool link_owed_ = false;    ///< The link has changed since then, without a notification.
    std::array<std::uint32_t, 2> offered_{};
    std::uint64_t features_ = 0;
    std::uint32_t link_ = 1;
    std::uint32_t rate_;
    std::uint32_t status_ = 0;
    std::uint32_t mailbox_ = 0;
    std::uint32_t event_head_ = 0;
    std::array<std::uint32_t, 9> enabled_{};
    std::vector<std::uint32_t> retained_;

    std::uint32_t slot_ = 0;
    std::uint32_t command_number_;
    std::vector<std::uint8_t> command_;

    std::array<std::vector<std::uint32_t>, 2> banks_;
    std::uint32_t active_ = 0;
    bool open_ = false;
    std::uint32_t generation_;
    bool holds_ = false;
    std::vector<Frame> frames_;
    std::uint32_t next_frame_ = 0;
    Engine engine_;
};

}  // namespace rehearsal
