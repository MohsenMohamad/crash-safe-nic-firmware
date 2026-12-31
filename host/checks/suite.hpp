#pragma once

#include <cstddef>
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
#include "host/checks/drain_check.hpp"
#include "host/checks/host_check.hpp"
#include "host/checks/journal.hpp"
#include "host/checks/loop_check.hpp"
#include "host/checks/pass_view.hpp"
#include "host/checks/queue_check.hpp"
#include "host/checks/queue_coverage.hpp"
#include "host/checks/record_check.hpp"
#include "host/checks/register_check.hpp"
#include "host/checks/restart_check.hpp"
#include "host/checks/ring_check.hpp"
#include "host/checks/time_check.hpp"
#include "host/checks/trace_check.hpp"
#include "host/checks/wait_meter.hpp"
#include "host/checks/wire_check.hpp"
#include "interface/observation.hpp"
#include "interface/testbench.hpp"

namespace nic::checks {

/// All checks on one record, read as a stream.
class Suite final : public Observer {
  public:
    /// `Cpu::test` is for a device without firmware: only CHK-REG, CHK-HARNESS and
    /// CHK-CLASS, and those of rings and chains. `stage` is the lowest stage that firmware
    /// and device model have, and `part` the lowest part of stage 3, 0 for none. `card_part`
    /// is that of the device model alone, 0 for the same.
    Suite(Profile profile, const PowerOn& options, Cpu cpu = Cpu::firmware, std::uint32_t stage = 1,
          std::uint32_t part = 0, std::uint32_t card_part = 0);

    void observe(const Observation& entry) noexcept override;

    // What the record does not hold. Call each before the call to the device model of
    // the same name.
    void post_command(std::span<const std::uint8_t> bytes, std::uint64_t now_ns);
    void receive(std::span<const std::uint8_t> bytes, std::uint64_t arrival_ns,
                 std::uint64_t classify_ns);
    void hold_old_generation(bool on);
    void set_memory(std::span<const GuestRegion> regions, std::uint64_t now_ns);
    void set_ring(std::uint32_t queue, const RingSetup& ring);
    void ring_doorbell(std::uint32_t queue, std::uint64_t now_ns);
    void finish_dma(std::uint64_t chain, DmaStep step, std::uint64_t now_ns);
    void expire_coalescing(std::uint32_t queue, std::uint64_t now_ns);
    /// The latency that this operation gets.
    void latency(std::uint64_t chain, DmaStep step, std::uint64_t latency_ns);
    /// A frame has come out of the cable.
    void sent(std::uint64_t time_ns, std::span<const std::byte> frame);
    /// The registers and answers that no entry announces. Needed after each call and around
    /// each access. At an access everything that is due at this time has happened.
    void show_registers(const Stimulus& card, bool at_access);
    /// The guest clock lets the card go on until `to_ns`.
    void step(std::uint64_t from_ns, std::uint64_t to_ns);
    /// The active bank as it is now. Needed at power-on, after each COMMIT and before
    /// each CC_DONE.
    void show_bank(const Stimulus& card);
    void show_bank(BankWords words);

    /// Returns `legal`. If it is false, CHK-HARNESS fails: the test made a call outside its
    /// limits.
    bool require(bool legal, std::string_view call, std::string_view limit, std::string actual);

    /// The host has stopped new work and let every deadline expire: CHK-DRAIN judges.
    void shut_down(const Stimulus& card) { drain_.shut_down(last_, timeline_, card); }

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
    [[nodiscard]] const QueueCoverage& queue_coverage() const { return queue_coverage_; }
    [[nodiscard]] const LoopCheck& loop() const { return loop_; }
    [[nodiscard]] const TraceCheck& trace() const { return trace_; }
    [[nodiscard]] TimeCheck& time() { return time_; }
    [[nodiscard]] const ClassCheck& classifier() const { return classifier_; }

  private:
    /// A call that concerns the rings comes at this time.
    void reach(std::uint64_t now_ns);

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
    RingCheck ring_;
    ChainCheck chain_;
    DmaCheck dma_;
    CountCheck count_;
    NotifyCheck notify_;
    QueueCheck queue_;
    RateCheck rate_;
    WireCheck wire_;
    DrainCheck drain_;
    std::vector<Member> members_;
    Observation last_;
    /// RingView::changes at the last look at the registers.
    std::uint64_t shown_changes_ = 0;
    WaitMeter waits_;
    Coverage coverage_;
    QueueCoverage queue_coverage_;
    Journal journal_;
};

}  // namespace nic::checks
