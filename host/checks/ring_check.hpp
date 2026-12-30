#pragma once

#include <cstdint>
#include <optional>

#include "host/checks/check.hpp"
#include "host/checks/pass_view.hpp"
#include "host/checks/ring_view.hpp"
#include "host/reference/ring.hpp"
#include "interface/observation.hpp"
#include "interface/testbench.hpp"

namespace nic::checks {

/// CHK-RING: the result of the validation (RNG-10 to RNG-16), the order in which chains
/// return, the bytes of the used ring, and the order functions of VHU-07.
class RingCheck final : public Check {
  public:
    RingCheck() : Check{CheckId::ring} {}

    void observe(const Observation& entry, const Timeline& before) override;
    void pass_time(const Observation& at, const Timeline& before) override;
    /// The answer to GET_VRING_BASE for each queue that cannot fetch (VHU-04).
    void check_base(const Observation& last, const Timeline& now, const Stimulus& card);

  private:
    void check_settled(const Observation& entry, const Timeline& before);
    void check_level(const Observation& entry, const Timeline& before);
    void check_state(const Observation& entry, const Timeline& before, std::uint32_t queue);
    void check_halted(const Observation& entry, const Timeline& before, std::uint32_t queue);
    bool check_aborted(const Observation& entry, const RingView::Queue& queue);
    void check_error(const Observation& entry, std::uint32_t queue, reference::Cause expected,
                     std::uint32_t told);
    void check_available(const Observation& entry, const Timeline& before);
    void check_fetch(const Observation& entry, const Timeline& before);
    void check_element(const Observation& entry, const Timeline& before);
    void check_index(const Observation& entry, const Timeline& before);
};

/// CHK-CHAIN: a queue fetches when it must and only then, each chain goes through its steps
/// and ends once.
class ChainCheck final : public Check {
  public:
    ChainCheck() : Check{CheckId::chain} {}

    void observe(const Observation& entry, const Timeline& before) override;
    void pass_time(const Observation& at, const Timeline& before) override;

  private:
    void check_settled(const Observation& entry, const Timeline& before);
    /// A chain that a queue has to take is taken.
    void check_ring_is_followed(const Observation& entry, const Timeline& before,
                                std::uint32_t queue);
    void check_fetch(const Observation& entry, const Timeline& before);
    void check_begin(const Observation& entry, const Timeline& before);
    void check_discard(const Observation& entry, const Timeline& before);
    void check_dropped(const Observation& entry, const Timeline& before,
                       const RingView::Queue& queue);
};

/// CHK-DMA: every byte that the device writes to guest memory belongs to an operation that
/// ends at this time, and is right. Compared in guest memory itself, so a write without an
/// entry shows too.
class DmaCheck final : public Check {
  public:
    DmaCheck() : Check{CheckId::dma} {}

    void observe(const Observation& entry, const Timeline& before) override;
    void pass_time(const Observation& at, const Timeline& before) override;

  private:
    void check_settled(const Observation& entry, const Timeline& before);
    void check_queue(const Observation& entry, const Timeline& before,
                     const RingView::Queue& queue);
    void check_operation(const Observation& entry, const Timeline& before,
                         const RingView::Chain& chain, DmaStep step);
    void check_write(const Observation& entry, const Timeline& before);
    bool writes_buffers(const Observation& entry, const RingView::Chain& chain);
    void check_end(const Observation& entry, const Timeline& before);
    void check_buffers(const Observation& entry, const RingView::Chain& chain);
    void check_used_ring(const Observation& entry, const RingView::UsedRing& ring,
                         const Timeline& before);
};

/// CHK-NOTIFY, as far as every chain is reported at once: after each used index in RUN and
/// ERROR the queue notifies if bit 0 of `avail.flags` is clear (COA-01, RNG-03). A queue that
/// leaves reports all its chains together when it is HALTED (COA-05).
class NotifyCheck final : public Check {
  public:
    NotifyCheck() : Check{CheckId::notify} {}

    void observe(const Observation& entry, const Timeline& before) override;
    void pass_time(const Observation& at, const Timeline& before) override;

  private:
    void check_settled(const Observation& entry, const Timeline& before);
    void check_flags(const Observation& entry, const Timeline& before);
    void check_before_access(const Observation& entry, const Timeline& before);
    void check_status(const Observation& entry, const Timeline& before);

    /// When a notification is due, until the host has got it.
    std::optional<std::uint64_t> status_ns_;
    bool reset_asked_ = false;  ///< At least one reset request since power-on.
    /// The link state changed behind the last reset request, and DRIVER_OK has not risen since.
    bool owed_ = false;
};

}  // namespace nic::checks
