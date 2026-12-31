#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include <span>
#include <utility>
#include <vector>

#include "engine.hpp"
#include "host/checks/check.hpp"
#include "host/checks/invariants.hpp"
#include "host/checks/judged.hpp"
#include "interface/observation.hpp"
#include "interface/testbench.hpp"
#include "tests/directed/rings.hpp"
#include "tests/directed/traffic.hpp"

namespace rehearsal {

/// Stands between the card and the checks and tells them something else than the card did.
/// The numbers of the entries stay without a gap.
class Tamper final : public nic::Observer {
  public:
    using Pass = std::function<void(const nic::Observation&)>;
    /// Gets each entry, and passes on what the checks shall see of it. It may change guest
    /// memory, too.
    using Edit = std::function<void(const nic::Observation&, const Pass&, directed::GuestMemory&)>;

    Tamper(Edit edit, nic::Observer& behind, directed::GuestMemory& memory)
        : edit_{std::move(edit)}, behind_{&behind}, memory_{&memory} {}
    void observe(const nic::Observation& entry) noexcept override;

  private:
    Edit edit_;
    nic::Observer* behind_;
    directed::GuestMemory* memory_;
    std::uint64_t number_ = 0;
};

/// Latencies of the profile: each 1,000 ns with seed 0, any of the legal ones with others.
class AnyLatency final : public nic::DmaTiming {
  public:
    AnyLatency(std::uint64_t seed, std::uint64_t longest_ns)
        : any_{seed != 0}, random_{seed}, longest_ns_{longest_ns} {}
    /// This operation takes longer than the profile says, or gets stuck.
    void set(std::uint32_t queue, nic::DmaStep step, std::uint64_t latency_ns) {
        fixed_[{queue, step}] = latency_ns;
    }
    void clear() { fixed_.clear(); }
    [[nodiscard]] std::uint64_t latency_ns(std::uint32_t queue, std::uint64_t chain,
                                           nic::DmaStep step) noexcept override;

  private:
    bool any_;
    std::mt19937_64 random_;
    std::uint64_t longest_ns_;
    std::map<std::pair<std::uint32_t, nic::DmaStep>, std::uint64_t> fixed_;
};

/// Changes what leaves the card before the checks get it.
class BadCable final : public nic::Wire {
  public:
    /// Returns whether the frame arrives at all.
    using Edit = std::function<bool(std::vector<std::byte>&)>;
    BadCable(Edit edit, nic::Wire& behind) : edit_{std::move(edit)}, behind_{&behind} {}
    void sent(std::uint64_t time_ns, std::span<const std::byte> frame) noexcept override {
        std::vector<std::byte> bytes{frame.begin(), frame.end()};
        if (edit_(bytes)) {
            behind_->sent(time_ns, bytes);
        }
    }

  private:
    Edit edit_;
    nic::Wire* behind_;
};

/// The stand-ins with rings under every check: each queue enabled, full RX rings and
/// DRIVER_OK.
class RingPlay final : public nic::Scheduler {
  public:
    struct Setup {
        Habits habits{.defect = {}, .seed = 0, .part = 1};
        nic::PowerOn options = {};
        nic::Profile profile = nic::Profile::primary;
        /// The queues that the host enables.
        std::uint32_t enabled = ~std::uint32_t{0};
        Tamper::Edit tamper = nullptr;
        /// Changes a frame on its way through the cable.
        BadCable::Edit cable = nullptr;
        /// Is asked before each access of the firmware.
        std::function<void(const nic::Access&, nic::Stimulus&)> before = nullptr;
        std::uint16_t base = 0;
        /// Follows the record behind the tamper.
        nic::checks::Invariants* invariants = nullptr;
    };
    explicit RingPlay(const Setup& setup);

    [[nodiscard]] nic::checks::JudgedMachine& card() { return *card_; }
    [[nodiscard]] directed::GuestMemory& memory() { return memory_; }
    [[nodiscard]] AnyLatency& latency() { return latency_; }
    [[nodiscard]] std::uint32_t control() const { return control_; }

    /// Asks this before each access of the firmware from now on.
    void interrupt(std::function<void(const nic::Access&, nic::Stimulus&)> before) {
        before_ = std::move(before);
    }
    void run_for(std::uint64_t time_ns) { card_->run_until(card_->now_ns() + time_ns); }
    /// Runs until no chain is in flight, 40 ms at most.
    void settle();
    /// Offers the frame and rings the doorbell.
    void transmit(std::uint32_t queue, const directed::Bytes& frame);
    /// The next chain of a TX queue, without a doorbell.
    void offer(std::uint32_t queue, const directed::Bytes& frame);
    /// The next command of the control queue, without a doorbell.
    void offer_command(const directed::Bytes& bytes);
    /// Through the control queue. Waits until it has ended.
    void command(const directed::Bytes& bytes);
    /// The driver takes the used buffers and offers them again.
    void refill();
    /// The driver resets the device, waits for its end, 60 ms at most, and starts again with
    /// empty TX and full RX rings.
    void restart_device();
    /// Sets the rings up and hands them to the card. No queue is enabled.
    void set_up_rings(std::uint16_t base);

    /// Closes the record. Returns every violation.
    [[nodiscard]] std::vector<nic::checks::Violation> finish();

  private:
    void before(const nic::Access& access, nic::Stimulus& stimulus) noexcept override {
        if (before_) {
            before_(access, stimulus);
        }
    }
    void after(const nic::Access& access, nic::Stimulus& stimulus) noexcept override;

    /// Passes the record on to INV-1 and INV-2.
    class Follower final : public nic::Observer {
      public:
        explicit Follower(nic::checks::Invariants* invariants) : invariants_{invariants} {}
        void observe(const nic::Observation& entry) noexcept override {
            if (invariants_ != nullptr) {
                invariants_->observe(entry);
            }
        }

      private:
        nic::checks::Invariants* invariants_;
    };

    directed::GuestMemory memory_;
    AnyLatency latency_;
    std::uint32_t control_;
    nic::checks::Invariants* invariants_;
    Follower follower_;
    std::function<void(const nic::Access&, nic::Stimulus&)> before_;
    std::unique_ptr<Tamper> tamper_;
    std::unique_ptr<BadCable> cable_;
    std::unique_ptr<nic::checks::JudgedMachine> card_;
    std::map<std::uint32_t, std::uint16_t> next_head_;
    std::map<std::uint32_t, std::uint16_t> taken_;
};

}  // namespace rehearsal
