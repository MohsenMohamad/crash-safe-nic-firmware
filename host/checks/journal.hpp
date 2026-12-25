#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "host/checks/pass_view.hpp"
#include "interface/observation.hpp"

namespace nic::checks {

/// One pass, or one start sequence, as observed.
struct PassRecord {
    std::uint64_t run = 0;               ///< 0 for an idle pass and a start sequence.
    std::optional<std::uint32_t> event;  ///< The served event.
    std::optional<std::uint32_t> time;   ///< Pass time or start time.
    std::uint32_t queues = 0;            ///< What a QUEUE pass wrote to QUEUE_PENDING.
    std::uint32_t pending = 0;           ///< The first value read from EV_PENDING.
    bool swept = false;
    std::vector<Access> accesses;

    /// The first value read from this register, and the values written to it.
    [[nodiscard]] std::optional<std::uint32_t> read(std::uint32_t address) const;
    [[nodiscard]] std::vector<std::uint32_t> written(std::uint32_t address) const;
};

struct StartRecord {
    std::uint32_t cause = 0;
    std::uint64_t time_ns = 0;
    PassRecord sequence;
    std::vector<PassRecord> passes;

    /// The events of the runs `first` to `last`, as far as they happened.
    [[nodiscard]] std::vector<std::uint32_t> events(std::uint64_t first, std::uint64_t last) const;
    [[nodiscard]] const PassRecord* run(std::uint64_t number) const;
};

/// The passes of a record, for the literal expectations of the rows. A long run
/// keeps the counters and switches the list off.
class Journal {
  public:
    void observe(const Observation& entry, const Timeline& before);
    void keep_passes(bool on) { keep_ = on; }

    [[nodiscard]] std::span<const StartRecord> starts() const { return starts_; }
    [[nodiscard]] std::uint64_t passes() const { return passes_; }
    [[nodiscard]] std::uint64_t feeds() const { return feeds_; }
    [[nodiscard]] std::uint64_t sweeps() const { return sweeps_; }
    [[nodiscard]] std::uint64_t last_feed_ns() const { return last_feed_ns_; }
    [[nodiscard]] std::uint64_t losses() const { return losses_; }
    [[nodiscard]] std::uint64_t last_loss_ns() const { return last_loss_ns_; }

  private:
    bool keep_ = true;
    std::vector<StartRecord> starts_;
    std::uint64_t passes_ = 0;
    std::uint64_t feeds_ = 0;
    std::uint64_t sweeps_ = 0;
    std::uint64_t last_feed_ns_ = 0;
    std::uint64_t losses_ = 0;
    std::uint64_t last_loss_ns_ = 0;
};

}  // namespace nic::checks
