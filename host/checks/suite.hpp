#pragma once

#include <array>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <vector>

#include "host/checks/check.hpp"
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

/// All checks of stage 1 on one record, read as a stream.
class Suite final : public Observer {
  public:
    /// `Cpu::test` is for a device without firmware: only CHK-REG and CHK-HARNESS.
    Suite(Profile profile, const PowerOn& options, Cpu cpu = Cpu::firmware);

    void observe(const Observation& entry) noexcept override;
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
    [[nodiscard]] const LoopCheck& loop() const { return loop_; }
    [[nodiscard]] const TraceCheck& trace() const { return trace_; }
    [[nodiscard]] TimeCheck& time() { return time_; }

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
    std::array<Member, 7> members_;
    WaitMeter waits_;
    Journal journal_;
};

}  // namespace nic::checks
