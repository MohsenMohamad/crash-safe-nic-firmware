#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "host/checks/command_view.hpp"
#include "host/checks/device_view.hpp"
#include "host/checks/host_view.hpp"
#include "host/checks/reconciler_view.hpp"
#include "host/checks/ring_view.hpp"
#include "host/checks/sweep.hpp"
#include "interface/observation.hpp"

namespace nic::checks {

enum class Phase : std::uint8_t { off, start, pass, between, waiting };

/// LOP-01 and LOP-02 for one set of pending events, which is not empty.
[[nodiscard]] std::uint32_t event_to_serve(std::uint32_t pending, std::uint64_t run,
                                           std::uint32_t rotated);

/// The events that a pass may serve, and whether it may serve none.
struct Choice {
    std::uint32_t events = 0;
    bool idle = false;
};

/// Where the CPU is, and what the firmware must know if it follows
/// docs/spec/firmware.md. All of it is derived from the record. It follows what the
/// firmware did, also when that was wrong, and leaves the judgement to the checks.
class PassView {
  public:
    PassView() { accesses_.reserve(spec::kAccessesPerPass); }

    /// `device` is its state before the entry, and `command` that after it.
    void apply(const Observation& entry, const DeviceView& device, const CommandView& command);

    [[nodiscard]] Phase phase() const { return phase_; }
    /// The accesses of the open pass, or of the start sequence.
    [[nodiscard]] std::span<const Access> accesses() const { return accesses_; }
    /// The first TIME_US value of the open pass, or of the last start sequence.
    [[nodiscard]] std::optional<std::uint32_t> pass_time() const { return pass_time_; }
    [[nodiscard]] std::optional<std::uint32_t> start_time() const { return start_time_; }
    [[nodiscard]] std::uint64_t started_ns() const { return started_ns_; }

    /// Runs since the CPU start, with the open one as soon as it has served.
    [[nodiscard]] std::uint64_t runs() const { return runs_; }
    [[nodiscard]] std::uint32_t rotated() const { return rotated_; }
    [[nodiscard]] bool last_pass_was_idle() const { return last_idle_; }

    /// The event that the open pass has served, and the accesses after its clear.
    [[nodiscard]] std::optional<std::uint32_t> served() const { return served_; }
    [[nodiscard]] std::uint32_t served_queues() const { return served_queues_; }
    [[nodiscard]] std::span<const Access> after_clear() const;

    /// What the open pass may serve, for the pending bits that it has read.
    [[nodiscard]] Choice choice() const;
    [[nodiscard]] std::uint32_t certain() const { return certain_; }
    [[nodiscard]] std::uint32_t possible() const { return possible_; }

    /// Whether a read or a write belongs to the handler of the open pass.
    [[nodiscard]] bool in_handler() const { return phase_ == Phase::pass && served_; }
    /// Whether the open pass is a TIMER pass that must sweep.
    [[nodiscard]] bool sweeps() const;
    [[nodiscard]] SweepResult sweep(const DeviceView& device) const;
    /// The due time of the next sweep, seen from the end of the open pass.
    [[nodiscard]] std::optional<std::uint32_t> next_sweep() const;
    /// Time since the last sweep at this pass time, by LOP-06.
    [[nodiscard]] std::optional<std::uint32_t> sweep_age() const;

  private:
    void start(const Observation& entry);
    void access(const Observation& entry, const DeviceView& device);
    void serve(std::uint32_t event);
    void end_pass(const DeviceView& device);
    void remember_levels(const DeviceView& device);
    void set_pending(std::uint32_t certain, std::uint32_t possible);

    Phase phase_ = Phase::off;
    std::vector<Access> accesses_;
    std::optional<std::uint32_t> pass_time_;
    std::optional<std::uint32_t> start_time_;
    std::uint64_t started_ns_ = 0;

    std::uint64_t runs_ = 0;
    std::uint32_t rotated_ = EVENT_LINK;
    bool last_idle_ = false;
    std::optional<std::uint32_t> served_;
    std::uint32_t served_queues_ = 0;
    std::size_t clear_index_ = 0;

    // The software-pending bits: those that are set, and those that may be.
    std::uint32_t certain_ = 0;
    std::uint32_t possible_ = 0;
    LastService last_;
    /// The firmware counts on a command that waits for TBL_OLDEST, so the table is expected not to
    /// be idle.
    bool command_waits_ = false;
    /// The open pass has written RESET_DONE.
    bool reset_done_ = false;
    /// The open pass has emptied the command slot.
    bool completed_ = false;

    std::uint32_t sweep_due_ = 0;
    std::uint32_t last_sweep_ = 0;
    bool sweep_requested_ = false;
};

/// The state that every check sees before an entry is applied. `stage` and `part` are those
/// of the firmware and the device model: some rules begin with the stage that has the parts.
/// `card_part` is the part of the device model alone. The rules of coalescing begin with it,
/// because the firmware has no share in them.
struct Timeline {
    std::uint32_t stage;
    std::uint32_t part;
    std::uint32_t card_part;
    DeviceView device;
    PassView cpu;
    CommandView command;
    HostView host;
    RingView rings;
    ReconcilerView reconciler;

    Timeline(Profile profile, const PowerOn& options, std::uint32_t for_stage,
             std::uint32_t for_part, std::uint32_t for_card)
        : stage{for_stage},
          part{for_part},
          card_part{std::max(for_part, for_card)},
          device{profile, options, for_stage, for_part},
          host{device.limits()},
          rings{device.numbers(), for_part, card_part} {}

    /// The control queue has filled the slot with this entry. Call it before the checks.
    void take_command(const Observation& entry) {
        const bool fills =
            entry.kind == Observed::level &&
            (entry.address == spec::reg(REG_CC_STATE) || entry.address == spec::reg(REG_CC_SEQ));
        const bool read = entry.kind == Observed::dma_end &&
                          entry.address == device.numbers().queues() - 1 &&
                          entry.value == std::to_underlying(DmaStep::data);
        if (part >= 1 && (fills || read) && !host.command()) {
            if (const auto bytes = rings.arriving_command()) {
                host.post(*bytes, device.features(), entry.time_ns);
            }
        }
    }

    void apply(const Observation& entry) {
        const PassView& before = cpu;
        rings.apply(entry, device, host);
        reconciler.apply(entry, device, before);
        if (stage >= 2) {
            const bool committed = command.commits() != 0;
            command.apply(entry, device, before);
            host.apply(entry, device, committed);
        }
        cpu.apply(entry, device, command);
        device.apply(entry);
        halt_at_command(entry);
    }

    /// A queue whose last chain goes at the moment of STOP or ABORT is HALTED at once. Its
    /// `level` is not needed, because the write has changed the state.
    void halt_at_command(const Observation& entry) {
        if (part < 2) {
            return;
        }
        for (const std::uint32_t queue : spec::SetBits{rings.busy()}) {
            const RingView::Queue& at = rings.queues()[queue];
            const std::uint32_t state = device.queue_state(queue);
            if (at.halted_ns == entry.time_ns && at.left_ns == entry.time_ns &&
                (state == spec::kStopping || state == spec::kAborting)) {
                device.halt(queue);
            }
        }
    }
};

}  // namespace nic::checks
