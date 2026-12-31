#pragma once

#include <cstdint>
#include <optional>

#include "host/reference/settings.hpp"

/// When one notification for several used chains is due: the table of
/// docs/spec/host-interface.md, *Notification coalescing*.
namespace nic::reference {

/// The chains of one RX or TX queue that are used and not reported yet. The control queue
/// has the setting (0, 0).
class Unreported {
  public:
    /// What has made a notification due.
    enum class Reason : std::uint8_t { each_chain, count, time, setting, halted };

    /// A chain is used in RUN or ERROR. If a notification is due, nothing waits afterwards.
    [[nodiscard]] std::optional<Reason> use(std::uint64_t now_ns, const Coalescing& setting);
    /// A chain is used in STOPPING or ABORTING, where it only counts.
    void use_quietly(std::uint64_t now_ns);
    /// COMMIT in RUN or ERROR, with the new setting.
    [[nodiscard]] std::optional<Reason> change(std::uint64_t now_ns, const Coalescing& setting);
    /// When the timer is due. Nothing while it does not run. A setting that has just come may
    /// give a time in the past.
    [[nodiscard]] std::optional<std::uint64_t> due_ns(const Coalescing& setting) const;
    /// Injection: a running timer is due now.
    void expire(std::uint64_t now_ns, const Coalescing& setting);
    /// A notification is due, whether it is sent or not. Returns how many chains it covers.
    std::uint32_t report();

    [[nodiscard]] std::uint32_t number() const { return number_; }

  private:
    void count(std::uint64_t now_ns);

    std::uint32_t number_ = 0;
    std::uint64_t first_ns_ = 0;  ///< When the first of them was used.
    std::optional<std::uint64_t> expired_ns_;
};

}  // namespace nic::reference
