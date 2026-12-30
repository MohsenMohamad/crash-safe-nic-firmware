#pragma once

#include <array>
#include <cstdint>
#include <optional>

#include "host/checks/spec.hpp"
#include "interface/observation.hpp"

namespace nic::checks {

class DeviceView;
class PassView;

/// What the queue reconciler of docs/spec/firmware.md must know: what the calls of the open
/// pass have read, the deadlines, and the queues under recovery. It follows the reads and
/// commands of the firmware, also wrong ones, and leaves the judgement to the checks.
class ReconcilerView {
  public:
    static constexpr std::size_t kMaxQueues = 9;

    /// The call of a queue in the open pass, or its second one after FORCE (QRC-06).
    struct Call {
        /// HOST_STATE as it was read last before Q_STATE.
        std::optional<std::uint32_t> host_state;
        std::optional<std::uint32_t> state;
        std::optional<std::uint32_t> host;     ///< Q_HOST
        bool outdated = false;                 ///< HOST_STATE was read again behind Q_STATE.
        std::optional<std::uint32_t> command;  ///< The last one of the pass.
        bool over = false;                     ///< It has its command, and no call follows.
    };

    /// One bit for each command that the table allows, and bit 0 for none.
    using Answer = std::uint32_t;

    void apply(const Observation& entry, const DeviceView& device, const PassView& cpu);

    [[nodiscard]] const Call& call(std::uint32_t queue) const { return calls_.at(queue); }
    /// The queues whose reconciler the open pass may call, and those that it must.
    [[nodiscard]] std::uint32_t callable(const PassView& cpu, std::uint32_t all) const;
    [[nodiscard]] std::uint32_t required(const PassView& cpu, std::uint32_t all) const;
    /// QRC-01 for what this call has read. What was not read may have been anything.
    [[nodiscard]] Answer answer(std::uint32_t queue, const DeviceView& device,
                                const PassView& cpu) const;

    /// The earliest deadline that runs.
    [[nodiscard]] std::optional<std::uint32_t> earliest_deadline() const;
    [[nodiscard]] bool recovers(std::uint32_t queue) const { return recovering_.at(queue); }

  private:
    /// The start of a deadline: a pass time, which a pass may read behind the state.
    struct Start {
        bool begun = false;
        std::optional<std::uint32_t> time_us;

        [[nodiscard]] std::optional<std::uint32_t> deadline() const {
            return time_us ? std::optional{*time_us + spec::kDeadlineUs} : std::nullopt;
        }
    };
    /// One visit of STOPPING or ABORTING. Behind a command, or a read that may have been a call,
    /// the firmware may forget its deadline at once, or call the reconciler once more for it. So a
    /// TIMER pass can begin the next visit, and nobody sees whether its read of the state was a
    /// call or the sweep.
    struct Visit {
        std::uint32_t state = 0;
        Start first;             ///< The first read that may have been a call.
        Start certain;           ///< The first one that was a call.
        bool commanded = false;  ///< It had its command, or may be over.
    };

    void read(const Observation& entry, const DeviceView& device, const PassView& cpu);
    void note_state(std::uint32_t queue, std::uint32_t state, const PassView& cpu);
    void note_time(std::uint32_t pass_time);
    void find_due(const PassView& cpu);
    [[nodiscard]] static bool is_over(const Start& start, std::uint32_t now);
    [[nodiscard]] Answer answer(std::uint32_t queue, std::uint32_t host_state, std::uint32_t state,
                                bool enabled, const DeviceView& device, const PassView& cpu) const;
    [[nodiscard]] Answer after_deadline(std::uint32_t queue, std::uint32_t state,
                                        std::uint32_t command, const PassView& cpu) const;

    std::array<Call, kMaxQueues> calls_{};
    std::array<std::optional<Visit>, kMaxQueues> visits_{};
    std::array<bool, kMaxQueues> recovering_{};
    std::optional<std::uint32_t> host_state_;
    // The queues of an open TIMER pass whose deadline may be over or is over.
    std::uint32_t may_be_due_ = 0;
    std::uint32_t due_ = 0;
    bool found_due_ = false;
    /// A deadline has begun whose pass time is not known yet.
    bool untimed_ = false;
};

}  // namespace nic::checks
