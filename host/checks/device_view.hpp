#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "host/checks/spec.hpp"
#include "interface/observation.hpp"
#include "interface/testbench.hpp"

namespace nic::checks {

/// The register contents that follow from the record so far, by the rules of
/// docs/spec/device-interface.md.
class DeviceView {
  public:
    DeviceView(Profile profile, const PowerOn& options);

    void apply(const Observation& entry);

    /// What a read of this address gives at this time, if the record says it.
    [[nodiscard]] std::optional<std::uint32_t> value(std::uint32_t address,
                                                     std::uint64_t time_ns) const;
    [[nodiscard]] std::uint32_t events() const;
    [[nodiscard]] std::uint32_t queues() const { return queues_; }
    [[nodiscard]] std::uint32_t time_us(std::uint64_t time_ns) const;
    [[nodiscard]] const spec::Numbers& numbers() const { return numbers_; }
    /// Whether the firmware finds the hardware that it was written for.
    [[nodiscard]] bool identity_matches() const { return identity_matches_; }

    [[nodiscard]] std::uint32_t timer_compare() const { return timer_compare_; }
    [[nodiscard]] bool timer_armed() const { return timer_due_ns_.has_value(); }
    /// When the armed timer fires.
    [[nodiscard]] std::optional<std::uint64_t> timer_due_ns() const { return timer_due_ns_; }
    [[nodiscard]] std::uint64_t watchdog_due_ns() const { return watchdog_due_ns_; }

  private:
    /// A register that the checks follow. It has no value while only a read can tell.
    struct Cell {
        bool followed = false;
        std::optional<std::uint32_t> value;
    };

    [[nodiscard]] Cell* cell(std::uint32_t address);
    [[nodiscard]] const Cell* cell(std::uint32_t address) const;
    void set(std::uint32_t offset, std::optional<std::uint32_t> value);
    void start(const Observation& entry);
    void write(const Observation& entry);
    void write_register(std::uint32_t offset, const Observation& entry);
    void arm(std::uint64_t time_ns);

    spec::Numbers numbers_;
    std::uint32_t first_time_us_;
    bool identity_matches_;
    std::vector<Cell> registers_;
    std::vector<Cell> retained_;
    std::uint32_t boot_count_ = 0;
    std::uint32_t events_ = 0;
    std::uint32_t queues_ = 0;
    std::uint32_t timer_compare_ = 0;
    std::optional<std::uint64_t> timer_due_ns_;
    std::uint64_t watchdog_due_ns_ = 0;
};

}  // namespace nic::checks
