#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "host/checks/bank.hpp"
#include "host/checks/spec.hpp"
#include "host/random/operation.hpp"
#include "host/random/tests/stand_in.hpp"
#include "host/random/tests/stand_in_queues.hpp"
#include "host/reference/settings.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"

namespace nic::random {

/// The device half of the stand-in: the registers and events of
/// docs/spec/device-interface.md that stage 2 has, and the queues if its scope has them.
class StandInCard final : public Stimulus, private Surroundings {
  public:
    StandInCard(Profile profile, const PowerOn& options, Observer& observer, Scheduler& scheduler,
                Flaw flaw, Scope scope);

    // The firmware side. Each access takes 100 ns.
    [[nodiscard]] std::uint32_t read(std::uint32_t address);
    void write(std::uint32_t address, std::uint32_t value);
    void mark(Observed kind) { record(kind, 0, 0); }
    /// Lets time pass up to `time_ns`, or until an event is pending. Returns whether one is.
    bool wait(std::optional<std::uint64_t> time_ns);

    // What the firmware half takes from the reference model instead of the registers.
    [[nodiscard]] const reference::Limits& limits() const { return limits_; }
    [[nodiscard]] const reference::Settings& settings() const { return state_.settings; }
    [[nodiscard]] const ByteString& command() const { return state_.command; }

    [[nodiscard]] std::uint64_t now_ns() const override { return state_.now_ns; }
    void set_link(bool up, std::uint32_t rate_kbit) override;
    void set_driver_ok(std::uint64_t negotiated_features) override;
    void post_command(std::span<const std::uint8_t> bytes) override;
    std::uint64_t receive(std::span<const std::uint8_t> bytes, std::uint64_t arrival_ns,
                          std::uint64_t classify_ns) override;
    void read_config() override;
    [[nodiscard]] std::uint32_t active_word(std::uint32_t offset) const override;
    void hold_old_generation(bool on) override;
    void raise_event(std::uint32_t event) override;
    void raise_queue(std::uint32_t queue) override;
    void lose_next(std::uint32_t event) override;

    // With queues.
    void set_host_enable(std::uint32_t queue, bool enabled) override;
    void request_reset() override;
    void set_memory(std::span<const GuestRegion> regions) override;
    void set_ring(std::uint32_t queue, const RingSetup& ring) override;
    void ring_doorbell(std::uint32_t queue) override;
    [[nodiscard]] std::uint16_t next_fetch(std::uint32_t queue) const override;
    void finish_dma(std::uint64_t chain, DmaStep step) override;
    void expire_coalescing(std::uint32_t queue) override;
    [[nodiscard]] std::uint32_t peek(std::uint32_t offset) const override;

    // It has none of these.
    void post_request(std::span<const std::uint8_t> bytes) override;
    void set_misuse(std::uint32_t bits) override;
    void restart_cpu(std::uint32_t cause) override;

    [[nodiscard]] std::uint64_t next_due_ns() const;

    /// Everything that can change, without the number of the next entry.
    struct Saved;
    [[nodiscard]] std::unique_ptr<const Saved> save() const;
    void restore(const Saved& saved);

  private:
    struct Frame {
        std::uint64_t number = 0;
        ByteString bytes;
        std::uint64_t arrival_ns = 0;
        std::uint64_t end_ns = 0;
        bool began = false;
        bool in_chain = false;  ///< Classified, and it keeps its generation until its chain ends.
        std::uint32_t generation = 0;
        std::uint32_t outcome = 0;
    };
    /// What the firmware has read last of a queue, which explains an illegal command.
    struct Shown {
        std::uint32_t state = 0;
        bool enabled = false;
    };
    struct State {
        std::uint64_t now_ns = 0;
        std::array<std::uint32_t, REG_QUEUE_BASE / 4> registers{};
        std::vector<std::uint32_t> retained;
        std::uint32_t events = 0;
        std::uint32_t queues = 0;
        std::uint32_t losses = 0;
        std::optional<std::uint64_t> timer_ns;

        ByteString command;
        std::vector<Frame> frames;
        std::uint64_t next_frame = 0;
        bool holds = false;

        checks::BankWords active;
        checks::BankWords shadow;
        bool open = false;
        reference::Settings settings;

        std::array<Shown, 9> shown{};
        std::uint32_t shown_host = 0;
        bool reset_since_shown = false;
        /// The shown link state has changed since the last reset request (HIF-04).
        bool status_owed = false;
        bool reset_heard = false;
    };
    /// In the order of BEH-01.
    enum class DueKind : std::uint8_t {
        end,
        queue_end,
        queue_look,
        timer,
        queue_coalescing,
        queue_limiter,
        arrival,
    };
    struct Due {
        std::uint64_t time_ns = 0;
        DueKind kind = DueKind::end;
        std::uint64_t frame = 0;
        auto operator<=>(const Due&) const = default;
    };

    // What the queues need.
    [[nodiscard]] bool link_up() const override { return reg(REG_LINK_STATE) == 1; }
    [[nodiscard]] std::uint32_t link_rate() const override { return reg(REG_LINK_RATE); }
    [[nodiscard]] bool driver_ok() const override {
        return reg(REG_HOST_STATE) == checks::spec::kDriverOk;
    }
    [[nodiscard]] bool reset_requested() const override {
        return (reg(REG_HOST_STATE) & checks::spec::kResetRequest) != 0;
    }
    void record(const Observation& entry) override;
    void change_queue(std::uint32_t queue) override;
    void fill_slot(std::span<const std::uint8_t> command) override { post_command(command); }
    void empty_slot() override;
    void end_frame(std::uint32_t frame, std::uint32_t outcome) override;
    [[nodiscard]] reference::Coalescing coalescing(std::uint32_t queue) const override;

    void record(Observed kind, std::uint32_t address, std::uint32_t value);
    void level(std::uint32_t offset, std::uint32_t value);
    void change(std::uint32_t event);

    [[nodiscard]] std::optional<Due> next_due() const;
    void apply(const Due& due);
    void settle(std::uint64_t time_ns, bool with_arrivals);
    void pass_time();

    void command_queue(std::uint32_t queue, std::uint32_t value);
    void finish_reset();
    void show_status(std::uint32_t value);

    [[nodiscard]] std::uint32_t load(std::uint32_t address) const;
    void store(std::uint32_t address, std::uint32_t value);
    void store_register(std::uint32_t offset, std::uint32_t value);
    void complete(std::uint32_t value);
    void control_table(std::uint32_t value);
    void misuse(std::uint32_t bit);
    void arm();

    [[nodiscard]] std::uint32_t& reg(std::uint32_t offset);
    [[nodiscard]] std::uint32_t reg(std::uint32_t offset) const;
    [[nodiscard]] std::uint32_t oldest() const;
    [[nodiscard]] bool table_is_idle() const { return reg(REG_TBL_OLDEST) == reg(REG_TBL_GEN); }
    /// The frames have changed. Shows it in TBL_OLDEST.
    void update_oldest();

    checks::spec::Numbers numbers_;
    reference::Limits limits_;
    Observer* observer_;
    Scheduler* scheduler_;
    Flaw flaw_;
    Scope scope_;
    std::uint32_t first_time_us_;

    std::uint64_t entries_ = 0;
    State state_;
    /// Only with queues.
    std::unique_ptr<StandInQueues> chains_;
};

struct StandInCard::Saved {
    State state;
    std::optional<StandInQueues::Saved> chains;
};

/// The words of a bank that holds these settings. Words without a meaning are left out.
[[nodiscard]] std::map<std::uint32_t, std::uint32_t> encode(const reference::Settings& settings);

}  // namespace nic::random
