#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "host/checks/bank.hpp"
#include "host/checks/spec.hpp"
#include "host/reference/settings.hpp"
#include "interface/observation.hpp"
#include "interface/testbench.hpp"

/// INV-1 and INV-2 of docs/verification/plan.md, for the explorer.
namespace nic::checks {

/// The first entry at which an invariant is visibly broken.
struct Broken {
    std::string_view invariant;  ///< `INV-1`, `INV-2`, or `HARNESS` for a mistake of the caller.
    std::uint64_t entry = 0;
    std::uint64_t time_ns = 0;
    std::string field;
    std::string expected;
    std::string actual;
};
[[nodiscard]] std::string to_string(const Broken& broken);

/// Follows one path. It is a small value: copy it when the machine is saved, and assign the
/// copy when that snapshot is restored. It begins with the power-on of the machine.
class Invariants {
  public:
    explicit Invariants(Profile profile);

    /// The driver puts a command into the control ring. The queue takes them in this order, and
    /// RESET_DONE forgets those that are left. `features` is the negotiated set.
    void offer_command(std::span<const std::uint8_t> bytes, std::uint64_t features);
    /// The settings of the card, right behind each COMMIT, as in Scheduler::after.
    void show_bank(const Stimulus& card);
    void show_bank(const BankWords& words);
    /// Whether a COMMIT was observed whose settings were not shown yet.
    [[nodiscard]] bool wants_bank() const { return wants_bank_; }

    /// Every entry of the record, in its order.
    void observe(const Observation& entry);
    /// Nothing else happens at this time: judges what is free only within one time. Call it at
    /// the end of a path.
    void finish(std::uint64_t now_ns) { pass_time(now_ns); }

    [[nodiscard]] const std::optional<Broken>& broken() const { return broken_; }
    /// What the verdicts of later entries depend on. Two states with the same key in the
    /// explorer must also have the same numbers here, so they belong into its key.
    [[nodiscard]] std::vector<std::uint32_t> key() const;

    /// INV-3 asks whether every state can come to one that is as the host wants it, and to one
    /// without a command that waits. Both read registers with `peek`.
    [[nodiscard]] static bool is_as_wanted(const Stimulus& card, Profile profile);
    [[nodiscard]] bool command_waits(const Stimulus& card) const;

  private:
    struct Queue {
        /// HALTED or DISABLED, and since when.
        bool stopped = true;
        std::uint64_t since_ns = 0;
        std::vector<std::uint64_t> chains;  ///< Fetched, and neither returned nor discarded.
    };
    /// Settings are numbers in a list that all copies share.
    using Number = std::uint32_t;
    struct Command {
        std::vector<std::uint8_t> bytes;
        std::uint64_t features = 0;
    };

    void fail(const Observation& at, std::string_view invariant, std::string field,
              std::string expected, std::string actual);
    void pass_time(std::uint64_t now_ns);
    void write(const Observation& entry);
    void level(const Observation& entry);
    void stop(std::uint32_t queue, std::uint64_t now_ns);
    /// Nothing reaches the driver from a queue that has stopped.
    void judge_silence(const Observation& entry);
    void end_chain(const Observation& entry);
    void end_command(const Observation& entry);
    /// The reset values, with the address of the old or of the new settings.
    [[nodiscard]] std::vector<Number> after_reset();
    [[nodiscard]] Number number_of(const reference::Settings& settings);
    /// What the first command makes of the settings. The old ones without a command.
    [[nodiscard]] Number next();

    spec::Numbers numbers_;
    reference::Limits limits_;
    std::vector<Queue> queues_;
    std::uint64_t now_ns_ = 0;
    std::uint32_t host_state_ = 0;
    /// Behind RESET_DONE, and before the first DRIVER_OK.
    std::optional<std::uint64_t> silent_since_ns_ = 0;
    std::vector<Command> commands_;
    std::shared_ptr<std::vector<reference::Settings>> settings_;
    Number old_ = 0;
    Number active_ = 0;
    bool wants_bank_ = false;
    Observation last_;
    /// The queue as it was before the last write of a command, which may be refused.
    std::optional<std::pair<std::uint32_t, Queue>> before_command_;
    std::optional<Broken> broken_;
};

}  // namespace nic::checks
