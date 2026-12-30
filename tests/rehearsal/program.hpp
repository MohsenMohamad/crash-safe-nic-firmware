#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <random>
#include <string_view>
#include <vector>

#include "card.hpp"
#include "host/reference/command.hpp"
#include "interface/registers.h"

namespace rehearsal {

/// The firmware up to part 2 of stage 3, as docs/spec/firmware.md describes it.
class Program {
  public:
    Program(Card& card, const Habits& habits)
        : card_{&card}, habits_{habits}, random_{habits.seed} {}

    /// Both end with Restarted if the CPU starts again.
    void start();
    void pass();
    [[nodiscard]] bool last_pass_was_idle() const { return idle_; }

  private:
    /// The values that a sweep expects.
    struct Expected {
        std::uint32_t host = 0;
        std::array<std::uint32_t, 9> queue_state{};
        std::array<std::uint32_t, 9> queue_host{};
        std::uint32_t command = 0;
        std::uint32_t command_number = 0;
        bool table_idle = true;
        std::uint32_t mailbox = 0;
        std::uint32_t link = 0;
        std::uint32_t rate = 0;
    };
    /// An execution that waits in step 4 or 5.
    struct Execution {
        std::uint32_t number = 0;
        std::vector<std::uint8_t> bytes;
        bool committed = false;
        std::uint32_t since_us = 0;
    };

    [[nodiscard]] bool has(std::string_view defect) const { return habits_.defect == defect; }
    /// Chooses a freedom. With seed 0 always no.
    [[nodiscard]] bool maybe() { return habits_.seed != 0 && (random_() & 1U) != 0; }

    std::uint32_t read(std::uint32_t offset);
    void write(std::uint32_t offset, std::uint32_t value);
    void read_time();
    void extra_read();
    void read_shuffled(std::vector<std::uint32_t> offsets);
    void trace(std::uint32_t code, std::uint32_t argument, std::uint32_t queue = 0xFF);
    void arm();

    [[nodiscard]] std::uint32_t choose(std::uint32_t pending);
    std::uint32_t clear(std::uint32_t event);
    void handle(std::uint32_t event, std::uint32_t queues);
    void serve_queues(std::uint32_t queues);
    void serve_host();
    /// Calls the reconciler of these queues, then the reset step.
    void reconcile(std::uint32_t queues, std::uint32_t host_state);
    /// Whether it asks for one more call.
    bool call(std::uint32_t queue, std::uint32_t host_state);
    /// The command of the table, 0 for none.
    [[nodiscard]] std::uint32_t decide(std::uint32_t queue, std::uint32_t state, bool enabled,
                                       std::uint32_t host_state);
    [[nodiscard]] std::uint32_t decide_running(std::uint32_t queue, std::uint32_t state,
                                               bool wanted, bool reset);
    [[nodiscard]] bool deadline_is_over(std::uint32_t queue, std::uint32_t state);
    void command_queue(std::uint32_t queue, std::uint32_t command);
    void write_rate(std::uint32_t queue);
    void step_reset();
    void commit_defaults();
    void serve_link();
    void serve_fatal();
    void serve_timer();
    [[nodiscard]] std::uint32_t sweep();
    [[nodiscard]] std::uint32_t too_old(std::uint32_t queues);

    void serve_command();
    void serve_table();
    void begin_execution(std::uint32_t number);
    void read_command(const std::vector<std::uint8_t>& bytes);
    [[nodiscard]] nic::reference::Verdict judge(const std::vector<std::uint8_t>& bytes);
    [[nodiscard]] nic::reference::Settings after(const std::vector<std::uint8_t>& bytes,
                                                 const nic::reference::Settings& before) const;
    /// Steps 4 to 6, as far as they go.
    void go_on(Execution& execution);
    /// The same in a TABLE pass, if the command is still there and no old frame is.
    void go_on_waiting(Execution& execution);
    void change_settings(const std::vector<std::uint8_t>& bytes);
    void commit_mac_in_two_steps(const std::vector<std::uint8_t>& bytes);
    void edit(const nic::reference::Settings& before, const nic::reference::Settings& wanted);
    void finish(std::uint32_t number, std::uint32_t status);
    [[nodiscard]] nic::reference::Settings active() const;

    Card* card_;
    Habits habits_;
    std::mt19937_64 random_;
    nic::reference::Limits limits_;
    std::uint64_t features_ = 0;

    bool failed_ = false;
    bool idle_ = false;
    std::uint32_t run_ = 0;
    std::uint32_t rotated_ = EVENT_LINK;
    std::uint32_t software_ = 0;
    Expected last_;
    std::uint32_t served_ = 0;
    std::optional<std::uint32_t> pass_time_;
    /// Whether this pass has done its extra read. More could break LOP-03.
    bool read_more_ = false;
    std::uint32_t last_sweep_ = 0;
    std::uint32_t sweep_due_ = 0;
    bool sweep_requested_ = false;
    std::optional<Execution> execution_;
    /// The number of the command that a recovery of the control queue took away.
    std::optional<std::uint32_t> old_number_;
    /// One visit of STOPPING or ABORTING.
    struct Visit {
        std::uint32_t state = 0;
        std::uint32_t start_us = 0;
    };
    [[nodiscard]] std::uint32_t deadline_of(const Visit& visit) const;
    std::array<std::optional<Visit>, 9> visits_{};
    std::uint32_t recovering_ = 0;
    /// The queues that have left RUN and were not seen in HALTED since.
    std::uint32_t leaving_ = 0;
    /// The defaults were committed for this request of a reset.
    bool defaults_done_ = false;
    bool reset_waits_ = false;
    std::optional<std::uint32_t> pass_rate_;
};

}  // namespace rehearsal
