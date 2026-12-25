#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <random>
#include <string>
#include <vector>

#include "interface/registers.h"
#include "script.hpp"

/// Writes legal records from the rules of docs/spec, for the self-tests of the
/// checks. It is neither firmware nor a device model: it emits entries, and it
/// implements no interface of interface/. It shares no code with the checks except
/// the numbers of host/checks/spec.hpp.
namespace script {

/// The freedoms of docs/verification/stage-1.md. The default is the plainest record.
struct Style {
    enum class PendingRead : std::uint8_t { once_at_the_end, after_each, only_if_different };
    enum class TimeRead : std::uint8_t { first, after_events, last };

    TimeRead time_read = TimeRead::first;
    PendingRead pending_read = PendingRead::once_at_the_end;
    bool shuffled_reads = false;
    bool extra_reads = false;
    bool rewrites_status = false;
    bool rewrites_magic = false;
    bool writes_queue_bit = false;
    bool pending_before_level = false;
    bool no_empty_waits = false;
    bool early_deadlines = false;
    std::uint64_t seed = 0;
};

[[nodiscard]] std::string describe(const Style& style);
/// All freedoms chosen at random from this seed.
[[nodiscard]] Style style_of(std::uint64_t seed);

class Generator {
  public:
    explicit Generator(Style style = {}, std::uint32_t first_time_us = 0,
                       nic::Profile profile = nic::Profile::primary);

    /// CPU start and start sequence.
    void start(std::uint32_t cause);
    /// One pass, and the begin of a wait if nothing was pending.
    void pass();
    /// Passes until the CPU waits and nothing is pending.
    void settle();
    /// Power-on, start sequence, eight passes, and the wait.
    void clear_start();
    /// Runs or waits until this time. No pass is open afterwards.
    void run_until(std::uint64_t time_ns);

    // Stimuli at the present time.
    void raise(std::uint32_t event);
    void raise_queue(std::uint32_t queue);
    /// The change of level of docs/verification/stage-1.md.
    void change(std::uint32_t event);
    void change_link(bool up);
    void change_rate(std::uint32_t rate_kbit);
    void request_reset();
    void enable(std::uint32_t queue, bool on);
    void lose_next(std::uint32_t event) { lose_ |= 1U << event; }

    /// Called after each clear, in its instant.
    std::function<void(std::uint32_t event)> after_clear;
    /// Called before each access.
    std::function<void(std::uint32_t address, bool write)> before_access;
    /// The CPU restarts with cause 2 before the access with this number since power-on.
    std::optional<std::uint64_t> restart_before;

    [[nodiscard]] Script& record() { return record_; }
    [[nodiscard]] bool waiting() const { return waiting_; }
    [[nodiscard]] std::uint32_t start_time() const { return start_time_; }
    [[nodiscard]] std::uint64_t accesses() const { return accesses_; }
    [[nodiscard]] std::uint32_t trace_count() const { return trace_count_; }

  private:
    struct Restarted {};
    struct Levels {
        std::uint32_t host = 0;
        std::array<std::uint32_t, 9> queue_host{};
        std::uint32_t command = 0;
        std::uint32_t command_number = 0;
        std::uint32_t oldest = 0;
        std::uint32_t mailbox = 0;
        std::uint32_t link = 1;
        std::uint32_t rate = 0;
        std::uint32_t misuse = 0;
        bool operator==(const Levels&) const = default;
    };

    void start_sequence(std::uint32_t cause);
    [[nodiscard]] bool start_sequence_ends(std::uint32_t cause);
    void handle(std::uint32_t event, std::uint32_t queues);
    /// One level that a sweep compares.
    struct SweepLevel {
        std::uint32_t event = 0;
        std::uint32_t queue = 0;
        std::vector<std::uint32_t> addresses;
        std::uint32_t expected = 0;
    };
    [[nodiscard]] std::vector<SweepLevel> sweep_levels();
    [[nodiscard]] static bool bit_is_clear(const SweepLevel& level, std::uint32_t events,
                                           std::uint32_t queues);
    /// Reads the pending register of this level.
    [[nodiscard]] bool is_lost(const SweepLevel& level);
    void sweep();
    void arm(std::uint32_t deadline);
    void trace(std::uint32_t code, std::uint32_t argument);
    void pass_body();

    std::uint32_t read(std::uint32_t address);
    void write(std::uint32_t address, std::uint32_t value);
    void access(std::uint32_t address, bool write);
    void read_time();
    void read_all(std::vector<std::uint32_t> addresses);
    void extra_read();
    [[nodiscard]] std::uint32_t value_of(std::uint32_t address) const;
    void apply(std::uint32_t address, std::uint32_t value);
    void fire_if_due();
    void set_level(std::uint32_t offset, std::uint32_t value);
    void set_bit(std::uint32_t event, std::optional<std::uint32_t> queue = {});
    void changed(std::uint32_t event,
                 const std::vector<std::pair<std::uint32_t, std::uint32_t>>& levels,
                 std::optional<std::uint32_t> queue = {});
    [[nodiscard]] std::uint32_t events() const;
    [[nodiscard]] bool coin() { return (random_() & 1U) != 0; }

    Style style_;
    nic::checks::spec::Numbers numbers_;
    Script record_;
    std::mt19937_64 random_;

    Levels levels_;
    std::uint32_t events_ = 0;
    std::uint32_t queues_ = 0;
    std::uint32_t lose_ = 0;
    std::uint32_t compare_ = 0;
    std::optional<std::uint64_t> fires_ns_;
    std::uint32_t status_ = 0;
    std::uint32_t starts_ = 0;
    std::uint32_t cause_ = 0;
    std::uint32_t state_ = 0;
    std::array<std::uint32_t, 2> features_{};
    std::uint32_t trace_count_ = 0;
    std::uint32_t magic_ = 0x12345678;

    std::uint64_t run_ = 0;
    std::uint32_t rotated_ = EVENT_LINK;
    std::uint32_t software_ = 0;
    Levels served_;
    std::uint32_t start_time_ = 0;
    std::optional<std::uint32_t> pass_time_;
    std::uint32_t sweep_due_ = 0;
    bool sweep_requested_ = false;
    bool waiting_ = false;
    bool idle_ = false;
    std::uint64_t accesses_ = 0;
};

}  // namespace script
