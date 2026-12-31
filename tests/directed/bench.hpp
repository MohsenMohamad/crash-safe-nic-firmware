#pragma once

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "host/checks/check.hpp"
#include "host/checks/journal.hpp"
#include "host/checks/judged.hpp"
#include "host/checks/pass_view.hpp"
#include "host/checks/suite.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"

/// The rows of docs/verification/stage-1.md and stage-2.md. A test suite is named after
/// its row, and the name of a neighbor begins with Neighbor.
namespace directed {

/// The lowest stage that the linked firmware and device model have. Its rules hold for
/// the rows and the checks. Each executable defines it.
[[nodiscard]] std::uint32_t built_stage();
/// The lowest part of stage 3 that both have, 0 for none.
[[nodiscard]] std::uint32_t built_part();
/// The same for the device model alone. The rules that the firmware has no share in hold from
/// this part on.
[[nodiscard]] std::uint32_t built_card_part();

/// A test fails if its trigger never happened. The runner of the planted defects
/// reads the line that `trigger` prints.
class Row : public testing::Test {
  protected:
    /// The stimulus took effect, as the record shows it. `seen` names what the test did
    /// and never what a correct answer to it is, because a wrong one has to reach the
    /// checks. Call it once or more, ahead of an ASSERT.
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

/// Called before and after each access.
struct Hooks {
    std::function<void(const nic::Access&)> on_before;
    std::function<void(const nic::Access&)> on_after;
    /// After the checks have seen the entry. Only for what the driver writes to guest memory.
    std::function<void(const nic::Observation&)> on_entry;
};

/// The firmware on the device model, with every check. A test that leaves before
/// `finish`, as after a failed ASSERT, still closes the record and reports every
/// violation. Otherwise the verdict of the checks would be lost.
class Bench final : public Hooks, public nic::Observer, public nic::Scheduler {
  public:
    explicit Bench(const nic::PowerOn& options = {}, nic::Profile profile = nic::Profile::primary);
    Bench(const Bench&) = delete;
    Bench& operator=(const Bench&) = delete;
    Bench(Bench&&) = delete;
    Bench& operator=(Bench&&) = delete;
    ~Bench() override;

    void observe(const nic::Observation& entry) noexcept override;
    void before(const nic::Access& access, nic::Stimulus& stimulus) noexcept override;
    void after(const nic::Access& access, nic::Stimulus& stimulus) noexcept override;

    [[nodiscard]] nic::checks::JudgedMachine& machine() { return *machine_; }
    [[nodiscard]] const nic::checks::JudgedMachine& machine() const { return *machine_; }
    [[nodiscard]] nic::checks::Suite& suite() { return machine_->suite(); }
    [[nodiscard]] const nic::checks::Suite& suite() const { return machine_->suite(); }
    [[nodiscard]] const nic::checks::PassView& cpu() const { return suite().timeline().cpu; }
    [[nodiscard]] const nic::checks::Journal& journal() const { return suite().journal(); }
    [[nodiscard]] const nic::checks::StartRecord& start(std::size_t index = 0) const;
    /// The run with this number of the first start. Fails the test if there is none.
    [[nodiscard]] nic::checks::PassRecord run(std::uint64_t number, std::size_t start = 0) const;
    /// What the device holds at this address.
    [[nodiscard]] std::optional<std::uint32_t> value(std::uint32_t address) const;
    /// All entries, from a call to `keep_entries` on.
    [[nodiscard]] const std::vector<nic::Observation>& entries() const { return entries_; }
    void keep_entries() { keep_entries_ = true; }
    /// For a long run: no entry and no pass from here on, only what the checks need.
    void keep_counters_only();
    /// The number of commands that have entered the slot.
    [[nodiscard]] std::size_t commands() const { return commands_; }
    /// The values written to CC_DONE, and the times of the COMMITs.
    [[nodiscard]] const std::vector<std::uint32_t>& answers() const { return answers_; }
    [[nodiscard]] const std::vector<std::uint64_t>& commits() const { return commits_; }
    /// Whether the last COMMIT was at this time.
    [[nodiscard]] bool committed_at(std::uint64_t time_ns) const {
        return !commits_.empty() && commits_.back() == time_ns;
    }
    /// The pair or the drop of a frame, by its number. Nothing before its end.
    [[nodiscard]] std::optional<std::uint32_t> outcome(std::uint64_t frame) const;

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
    std::vector<nic::Observation> entries_;
    bool keep_entries_ = false;
    std::size_t commands_ = 0;
    std::vector<std::uint32_t> answers_;
    std::vector<std::uint64_t> commits_;
    std::map<std::uint64_t, std::uint32_t> outcomes_;
    bool finished_ = false;
    std::unique_ptr<nic::checks::JudgedMachine> machine_;
};

/// The device alone. The test plays the CPU. It ends like a `Bench`.
class DeviceBench final : public nic::Observer {
  public:
    /// `time_us` is the first value of TIME_US.
    explicit DeviceBench(std::uint32_t time_us);
    explicit DeviceBench(const nic::PowerOn& options, nic::Profile profile = nic::Profile::primary);
    DeviceBench(const DeviceBench&) = delete;
    DeviceBench& operator=(const DeviceBench&) = delete;
    DeviceBench(DeviceBench&&) = delete;
    DeviceBench& operator=(DeviceBench&&) = delete;
    ~DeviceBench() override;

    void observe(const nic::Observation& entry) noexcept override;

    std::uint32_t read(std::uint32_t offset);
    void write(std::uint32_t offset, std::uint32_t value);
    [[nodiscard]] nic::checks::JudgedDevice& device() { return *device_; }
    [[nodiscard]] const nic::checks::JudgedDevice& device() const { return *device_; }
    [[nodiscard]] nic::checks::Suite& suite() { return device_->suite(); }
    [[nodiscard]] bool timer_fired() const { return timer_fired_; }
    /// All entries, from a call to `keep_entries` on.
    [[nodiscard]] const std::vector<nic::Observation>& entries() const { return entries_; }
    void keep_entries() { keep_entries_ = true; }
    /// The number of COMMITs that the test has written.
    [[nodiscard]] std::size_t commits() const { return commits_; }
    /// The pair or the drop of a frame, by its number. Nothing before its end.
    [[nodiscard]] std::optional<std::uint32_t> outcome(std::uint64_t frame) const;
    void finish(std::initializer_list<nic::checks::CheckId> needed = {
                    nic::checks::CheckId::harness, nic::checks::CheckId::registers});

  private:
    std::vector<nic::Observation> entries_;
    bool keep_entries_ = false;
    bool timer_fired_ = false;
    std::size_t commits_ = 0;
    std::map<std::uint64_t, std::uint32_t> outcomes_;
    bool finished_ = false;
    std::unique_ptr<nic::checks::JudgedDevice> device_;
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
