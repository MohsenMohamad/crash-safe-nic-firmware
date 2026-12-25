#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <vector>

#include "host/checks/bank.hpp"
#include "host/checks/spec.hpp"
#include "host/random/operation.hpp"
#include "host/random/tests/stand_in.hpp"
#include "host/reference/settings.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"

namespace nic::random {

/// The device half of the stand-in: the registers and events of
/// docs/spec/device-interface.md that stage 2 has.
class StandInCard final : public Stimulus {
  public:
    StandInCard(Profile profile, const PowerOn& options, Observer& observer, Scheduler& scheduler,
                Flaw flaw);

    // The firmware side. Each access takes 100 ns.
    [[nodiscard]] std::uint32_t read(std::uint32_t address);
    void write(std::uint32_t address, std::uint32_t value);
    void mark(Observed kind) { record(kind, 0, 0); }
    /// Lets time pass up to `time_ns`, or until an event is pending. Returns whether one is.
    bool wait(std::optional<std::uint64_t> time_ns);

    // What the firmware half takes from the reference model instead of the registers.
    [[nodiscard]] const reference::Limits& limits() const { return limits_; }
    [[nodiscard]] const reference::Settings& settings() const { return settings_; }
    [[nodiscard]] const ByteString& command() const { return command_; }

    [[nodiscard]] std::uint64_t now_ns() const override { return now_ns_; }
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

    // Stage 2 has none of these.
    void set_host_enable(std::uint32_t queue, bool enabled) override;
    void request_reset() override;
    void post_request(std::span<const std::uint8_t> bytes) override;
    void set_misuse(std::uint32_t bits) override;
    void restart_cpu(std::uint32_t cause) override;

  private:
    struct Frame {
        std::uint64_t number = 0;
        ByteString bytes;
        std::uint64_t arrival_ns = 0;
        std::uint64_t end_ns = 0;
        bool began = false;
        std::uint32_t generation = 0;
        std::uint32_t outcome = 0;
    };
    /// In the order of BEH-01.
    enum class DueKind : std::uint8_t { end, timer, arrival };
    struct Due {
        std::uint64_t time_ns = 0;
        DueKind kind = DueKind::end;
        std::uint64_t frame = 0;
        auto operator<=>(const Due&) const = default;
    };

    void record(Observed kind, std::uint32_t address, std::uint32_t value);
    void level(std::uint32_t offset, std::uint32_t value);
    void change(std::uint32_t event);

    [[nodiscard]] std::optional<Due> next_due() const;
    void apply(const Due& due);
    void settle(std::uint64_t time_ns, bool with_arrivals);
    void pass_time();

    [[nodiscard]] std::uint32_t load(std::uint32_t address);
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
    std::uint32_t first_time_us_;

    std::uint64_t now_ns_ = 0;
    std::uint64_t entries_ = 0;
    std::map<std::uint32_t, std::uint32_t> registers_;
    std::vector<std::uint32_t> retained_;
    std::uint32_t events_ = 0;
    std::uint32_t queues_ = 0;
    std::uint32_t losses_ = 0;
    std::optional<std::uint64_t> timer_ns_;

    ByteString command_;
    std::vector<Frame> frames_;
    std::uint64_t next_frame_ = 0;
    bool holds_ = false;

    checks::BankWords active_;
    checks::BankWords shadow_;
    bool open_ = false;
    reference::Settings settings_;
};

/// The words of a bank that holds these settings. Words without a meaning are left out.
[[nodiscard]] std::map<std::uint32_t, std::uint32_t> encode(const reference::Settings& settings);

}  // namespace nic::random
