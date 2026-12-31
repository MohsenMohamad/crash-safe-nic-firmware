#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <utility>

#include "host/checks/spec.hpp"
#include "host/random/tests/stand_in.hpp"
#include "host/random/tests/stand_in_card.hpp"

namespace nic::random {

/// The state of the reconciler. An unused word holds 0.
struct ReconcilerMemory {
    struct Queue {
        std::uint32_t state = 0;
        std::uint32_t host = 0;
        // Of the last service.
        std::uint32_t served_state = 0;
        std::uint32_t served_host = 0;
        std::uint32_t recovers = 0;
        /// STOPPING or ABORTING since the last visit, and when that is over.
        std::uint32_t visit = 0;
        std::uint32_t due_us = 0;
    };
    std::array<Queue, 9> queues{};
    std::uint32_t recovering = 0;  ///< Found by this sweep.
    std::uint32_t defaults = 0;    ///< The settings of this reset are committed.
    std::uint32_t waits_for_table = 0;
};

/// The part of the firmware half that starts, stops and resets the queues, by
/// docs/spec/firmware.md, Queue reconciler and Host reset.
class StandInReconciler {
  public:
    /// Writes a trace record of a queue command, or the one of a finished reset.
    using Trace =
        std::function<void(std::uint32_t code, std::uint32_t argument, std::uint32_t queue)>;

    StandInReconciler(StandInCard& card, ReconcilerMemory& memory,
                      const checks::spec::Numbers& numbers, Flaw flaw, Trace trace)
        : card_{&card},
          memory_{&memory},
          numbers_{numbers},
          flaw_{flaw},
          trace_{std::move(trace)} {}

    void begin_pass(std::uint32_t time_us);
    /// HOST_STATE, once in a pass.
    std::uint32_t host_state();

    /// One call for each of these queues, and then the reset step. Only what a QUEUE pass
    /// reads is the last service of a queue.
    void call(std::uint32_t queues, bool serves);
    /// Ends the reset if nothing is in the way.
    void reset_step();
    /// What the last reset step has read last.
    [[nodiscard]] std::optional<bool> table_idle() const { return table_idle_; }
    [[nodiscard]] bool waits_for_table() const { return memory_->waits_for_table != 0; }

    // The TIMER pass.
    /// Compares the levels, and finds stuck operations. Returns whether an event was lost.
    [[nodiscard]] bool sweep();
    [[nodiscard]] std::uint32_t due_queues() const;
    /// The earliest deadline that has not come.
    [[nodiscard]] std::optional<std::uint32_t> deadline() const;

  private:
    using Queue = ReconcilerMemory::Queue;

    [[nodiscard]] std::uint32_t get(std::uint32_t queue, std::uint32_t offset);
    void set(std::uint32_t queue, std::uint32_t offset, std::uint32_t value);
    void reconcile(std::uint32_t queue);
    [[nodiscard]] std::uint32_t choose(std::uint32_t queue, bool wanted);
    void prepare(std::uint32_t queue);

    StandInCard* card_;
    ReconcilerMemory* memory_;
    checks::spec::Numbers numbers_;
    Flaw flaw_;
    Trace trace_;
    // Only within a pass.
    std::uint32_t time_us_ = 0;
    std::optional<std::uint32_t> host_state_;
    std::optional<std::uint32_t> link_rate_;
    std::optional<bool> table_idle_;
};

}  // namespace nic::random
