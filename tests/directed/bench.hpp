#pragma once

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "host/checks/check.hpp"
#include "host/checks/journal.hpp"
#include "host/checks/pass_view.hpp"
#include "host/checks/record_check.hpp"
#include "host/checks/suite.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"

/// The rows of docs/verification/stage-1.md. A test suite is named after its row, and
/// the name of a neighbor begins with Neighbor.
namespace directed {

/// A test fails if its trigger never happened. The runner of the planted defects
/// reads the line that `trigger` prints.
class Row : public testing::Test {
  protected:
    /// The stimulus took effect, as the record shows it. Call it once or more.
    void trigger(bool seen, std::string_view what);
    void TearDown() override;

  private:
    bool triggered_ = false;
};

/// Marks the test as one without a verdict.
void no_verdict(std::string_view reason);

/// The checks that the environment variable NICT_CHECK_OFF names, with commas between
/// them. Only the qualification of the planted defects sets it.
std::vector<nic::checks::CheckId> checks_off();

/// The firmware on the device model, with every check. A test that leaves before
/// `finish`, as after a failed ASSERT, still closes the record and reports every
/// violation. Otherwise the verdict of the checks would be lost.
class Bench final : public nic::Observer, public nic::Scheduler {
  public:
    explicit Bench(const nic::PowerOn& options = {}, nic::Profile profile = nic::Profile::primary);
    Bench(const Bench&) = delete;
    Bench& operator=(const Bench&) = delete;
    Bench(Bench&&) = delete;
    Bench& operator=(Bench&&) = delete;
    ~Bench() override;

    // Called before and after each access.
    std::function<void(const nic::Access&)> on_before;
    std::function<void(const nic::Access&)> on_after;

    void observe(const nic::Observation& entry) noexcept override;
    void before(const nic::Access& access, nic::Stimulus& stimulus) noexcept override;
    void after(const nic::Access& access, nic::Stimulus& stimulus) noexcept override;

    [[nodiscard]] nic::Machine& machine() { return *machine_; }
    [[nodiscard]] nic::checks::Suite& suite() { return suite_; }
    [[nodiscard]] const nic::checks::PassView& cpu() const { return suite_.timeline().cpu; }
    [[nodiscard]] const nic::checks::Journal& journal() const { return suite_.journal(); }
    [[nodiscard]] const nic::checks::StartRecord& start(std::size_t index = 0) const;
    /// The run with this number of the first start. Fails the test if there is none.
    [[nodiscard]] nic::checks::PassRecord run(std::uint64_t number, std::size_t start = 0) const;
    /// What the device holds at this address.
    [[nodiscard]] std::optional<std::uint32_t> value(std::uint32_t address) const;
    /// All entries, from a call to `keep_entries` on.
    [[nodiscard]] const std::vector<nic::Observation>& entries() const { return entries_; }
    void keep_entries() { keep_entries_ = true; }

    /// Start sequence, runs 1 to 8, and the wait.
    void clear_start();
    /// Passes until nothing is pending.
    void drain();
    void raise(std::uint32_t event);
    /// The change of level of docs/verification/stage-1.md. For QUEUE it is queue 0.
    void change(std::uint32_t event);
    /// Raises the event again in the instant after each clear.
    void keep_pending(const std::vector<std::uint32_t>& events);

    /// Closes the record. Every violation and every idle check fails the test.
    void finish(std::initializer_list<nic::checks::CheckId> needed = {
                    nic::checks::CheckId::harness, nic::checks::CheckId::registers,
                    nic::checks::CheckId::loop, nic::checks::CheckId::time,
                    nic::checks::CheckId::trace, nic::checks::CheckId::host,
                    nic::checks::CheckId::restart});

  private:
    nic::checks::Suite suite_;
    nic::checks::Tally tally_;
    std::vector<nic::Observation> entries_;
    bool keep_entries_ = false;
    bool finished_ = false;
    std::unique_ptr<nic::Machine> machine_;
};

/// The device alone. The test plays the CPU. It ends like a `Bench`.
class DeviceBench final : public nic::Observer {
  public:
    /// `time_us` is the first value of TIME_US.
    explicit DeviceBench(std::uint32_t time_us);
    DeviceBench(const DeviceBench&) = delete;
    DeviceBench& operator=(const DeviceBench&) = delete;
    DeviceBench(DeviceBench&&) = delete;
    DeviceBench& operator=(DeviceBench&&) = delete;
    ~DeviceBench() override;

    void observe(const nic::Observation& entry) noexcept override;

    std::uint32_t read(std::uint32_t offset);
    void write(std::uint32_t offset, std::uint32_t value);
    [[nodiscard]] nic::Device& device() { return *device_; }
    [[nodiscard]] bool timer_fired() const { return timer_fired_; }
    void finish(std::initializer_list<nic::checks::CheckId> needed = {
                    nic::checks::CheckId::harness, nic::checks::CheckId::registers});

  private:
    nic::PowerOn options_;
    nic::checks::Suite suite_;
    nic::checks::Tally tally_;
    bool timer_fired_ = false;
    bool finished_ = false;
    std::unique_ptr<nic::Device> device_;
};

/// Whether this access is the clear that serves the event.
[[nodiscard]] bool clears(const nic::Access& access, std::uint32_t event);

/// The registers that hold the level of an event, all queues for QUEUE. `change_of`
/// names the one that `Bench::change` changes.
[[nodiscard]] std::vector<std::uint32_t> levels_of(std::uint32_t event);

/// The seven events that have a level, for parameters.
inline constexpr std::array<std::uint32_t, 7> kWithLevel = {
    EVENT_FATAL, EVENT_HOST, EVENT_QUEUE, EVENT_CTRL, EVENT_TABLE, EVENT_MBOX, EVENT_LINK};
[[nodiscard]] std::string event_name(const testing::TestParamInfo<std::uint32_t>& info);

}  // namespace directed
