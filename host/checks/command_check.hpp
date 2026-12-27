#pragma once

#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>

#include "host/checks/check.hpp"
#include "host/checks/pass_view.hpp"
#include "interface/observation.hpp"

namespace nic::checks {

/// CHK-ACK: one completion per command, with the status of the reference model. With OK
/// not before the COMMIT, and not while a frame holds an old generation (CCX-06).
class AckCheck final : public Check {
  public:
    AckCheck() : Check{CheckId::acknowledge} {}

    void observe(const Observation& entry, const Timeline& before) override;
    /// Whether it rejected this entry.
    [[nodiscard]] bool rejected(const Observation& entry) const;

  private:
    void reject(const Observation& entry, std::string_view rule, std::string_view field,
                std::string expected, std::string actual);

    std::optional<std::uint64_t> rejected_;
};

/// CHK-BANK: at each CC_DONE that CHK-ACK accepts, the active bank holds the one legal
/// set of settings, and TBL_GEN rose by 1 for OK and by 0 for ERR. At RESET_DONE it holds
/// the values of the reset (RST-03), written once and behind which no frame holds older ones.
class BankCheck final : public Check {
  public:
    explicit BankCheck(const AckCheck& ack) : Check{CheckId::bank}, ack_{&ack} {}

    void observe(const Observation& entry, const Timeline& before) override;

  private:
    void check_reset(const Observation& entry, const Timeline& before);

    const AckCheck* ack_;
    /// The open transaction has the defaults, and how many of these were committed since the
    /// request of the reset and since the CPU start.
    bool defaults_ = false;
    std::uint32_t resets_ = 0;
};

/// CHK-WINDOW: an execution reads each word of the command window at most once (CCX-01).
/// A new one begins with a CPU start or with the next command.
class WindowCheck final : public Check {
  public:
    WindowCheck() : Check{CheckId::window} {}

    void observe(const Observation& entry, const Timeline& before) override;

  private:
    std::set<std::uint32_t> read_;
};

}  // namespace nic::checks
