#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "host/checks/check.hpp"
#include "host/checks/pass_view.hpp"
#include "interface/observation.hpp"
#include "interface/testbench.hpp"

namespace nic::checks {

/// The part of CHK-REG about the limiter (DEV-08) and the wire (DEV-09): each TX chain is
/// fetched at the first nanosecond at which its tokens suffice, and each frame leaves in
/// its turn, at its time and with its bytes.
class WireCheck final : public Check {
  public:
    WireCheck() : Check{CheckId::registers} {}

    void observe(const Observation& entry, const Timeline& before) override;
    void pass_time(const Observation& at, const Timeline& before) override;
    /// The far end of the cable gets a frame.
    void sent(std::uint64_t time_ns, std::span<const std::byte> frame);

  private:
    struct Frame {
        std::uint64_t time_ns = 0;
        std::vector<std::uint8_t> bytes;
    };

    void check_limiter(const Observation& entry, const Timeline& before);
    void check_wire(const Observation& entry, const Timeline& before);
    void check_sent(const Observation& entry, const Timeline& before);
    void check_cable(const Observation& entry);

    /// What the record says, and what came out of the cable. Either may be first.
    std::vector<Frame> recorded_;
    std::vector<Frame> received_;
};

/// CHK-COUNT: the counters, Q_BYTES and Q_INFLIGHT, and with them both equations of the
/// packet accounting (BEH-03, BEH-04, BEH-06). Q_THROTTLED and Q_AGE_US follow the same
/// chains, so they are compared here too.
class CountCheck final : public Check {
  public:
    CountCheck() : Check{CheckId::count} {}

    void observe(const Observation& entry, const Timeline& before) override;
    void pass_time(const Observation& at, const Timeline& before) override;
    /// Compares all registers of the card with the record. Returns whether that is final: not if
    /// a queue may still look at its ring at this time, before the next access.
    bool compare(const Observation& last, const Timeline& now, const Stimulus& card,
                 bool at_access);

  private:
    void report(const Observation& entry, const Timeline& now, std::uint32_t address,
                std::uint32_t expected, std::uint32_t actual);
    void check_settled(const Observation& at, const Timeline& before);
    void check_frame(const Observation& entry, const Timeline& before);
};

}  // namespace nic::checks
