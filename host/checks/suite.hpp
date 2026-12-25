#pragma once

#include <array>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "host/checks/bank.hpp"
#include "host/checks/check.hpp"
#include "host/checks/class_check.hpp"
#include "host/checks/command_check.hpp"
#include "host/checks/coverage.hpp"
#include "host/checks/host_check.hpp"
#include "host/checks/journal.hpp"
#include "host/checks/loop_check.hpp"
#include "host/checks/pass_view.hpp"
#include "host/checks/record_check.hpp"
#include "host/checks/register_check.hpp"
#include "host/checks/restart_check.hpp"
#include "host/checks/time_check.hpp"
#include "host/checks/trace_check.hpp"
#include "host/checks/wait_meter.hpp"
#include "interface/observation.hpp"
#include "interface/testbench.hpp"

namespace nic::checks {

/// All checks on one record, read as a stream.
class Suite final : public Observer {
  public:
    /// `Cpu::test` is for a device without firmware: only CHK-REG, CHK-HARNESS and
    /// CHK-CLASS. `stage` is the lowest stage that firmware and device model have.
    Suite(Profile profile, const PowerOn& options, Cpu cpu = Cpu::firmware,
          std::uint32_t stage = 1);

    void observe(const Observation& entry) noexcept override;

    // What the record does not hold. Call each before the call to the device model of
    // the same name.
    void post_command(std::span<const std::uint8_t> bytes, std::uint64_t now_ns);
    void receive(std::span<const std::uint8_t> bytes, std::uint64_t arrival_ns,
                 std::uint64_t classify_ns);
    void hold_old_generation(bool on);
    /// The active bank as it is now. Needed at power-on, after each COMMIT and before
    /// each CC_DONE.
    void show_bank(const Stimulus& card);
    void show_bank(BankWords words);

    /// Returns `legal`. If it is false, CHK-HARNESS fails: the test made a call outside its
    /// limits.
    bool require(bool legal, std::string_view call, std::string_view limit, std::string actual);

    /// Ends the record with the count of the scheduler.
    void finish(const Tally& seen);

    /// Switches the verdicts off and on. They follow the record all the same.
    /// CHK-HARNESS always judges.
    void judge(bool on);
    /// Leaves out one check, for the last step of a qualification.
    void leave_out(CheckId check);

    /// Every violation, the earliest entry first.
    [[nodiscard]] std::vector<Violation> violations() const;
    /// One line for each violation. Empty if there is none.
    [[nodiscard]] std::string report() const;
    /// The checks of this list that never had anything to judge.
    [[nodiscard]] std::string idle_checks(std::initializer_list<CheckId> needed) const;

    [[nodiscard]] const Timeline& timeline() const { return timeline_; }
    [[nodiscard]] const Journal& journal() const { return journal_; }
    [[nodiscard]] Journal& journal() { return journal_; }
    [[nodiscard]] const WaitMeter& waits() const { return waits_; }
    [[nodiscard]] const Coverage& coverage() const { return coverage_; }
    [[nodiscard]] const LoopCheck& loop() const { return loop_; }
    [[nodiscard]] const TraceCheck& trace() const { return trace_; }
    [[nodiscard]] TimeCheck& time() { return time_; }
    [[nodiscard]] const ClassCheck& classifier() const { return classifier_; }

  private:
    struct Member {
        Check* check = nullptr;
        bool active = true;
    };

    Timeline timeline_;
    RecordCheck record_;
    RegisterCheck registers_;
    LoopCheck loop_;
    TimeCheck time_;
    TraceCheck trace_;
    HostCheck host_;
    RestartCheck restart_;
    AckCheck ack_;
    BankCheck bank_;
    WindowCheck window_;
    ClassCheck classifier_;
    std::array<Member, kCheckCount> members_;
    WaitMeter waits_;
    Coverage coverage_;
    Journal journal_;
};

}  // namespace nic::checks
