#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "interface/firmware_port.h"
#include "interface/testbench.hpp"
#include "model/hardware.hpp"
#include "model/native_cpu.h"
#include "model/state.hpp"
#include "model/stimulated.hpp"

namespace nic {
namespace {

constexpr std::uint64_t kNoLimit = std::numeric_limits<std::uint64_t>::max();

/// Names one machine as long as a snapshot of it exists, so a later one has another name.
using Name = std::shared_ptr<const char>;

class MachineSnapshot final : public Snapshot {
  public:
    MachineSnapshot(Name name, const Hardware& device, std::span<const std::byte> firmware)
        : name_{std::move(name)},
          device_{device.state()},
          firmware_{firmware.begin(), firmware.end()} {}

    [[nodiscard]] const Name& name() const { return name_; }
    [[nodiscard]] const State& device() const { return device_; }
    [[nodiscard]] std::span<const std::byte> firmware() const { return firmware_; }

  private:
    Name name_;  ///< Nothing if no machine can take it back.
    State device_;
    std::vector<std::byte> firmware_;
};

class NativeMachine final : public Stimulated<Machine> {
  public:
    NativeMachine(Profile profile, const PowerOn& options, Observer& observer, Scheduler& scheduler)
        : Stimulated{profile, options, observer},
          scheduler_{&scheduler},
          state_fill_{options.state_fill} {
        if (!native_cpu_attach()) {
            hardware().fault();
        }
    }
    NativeMachine(const NativeMachine&) = delete;
    NativeMachine& operator=(const NativeMachine&) = delete;
    NativeMachine(NativeMachine&&) = delete;
    NativeMachine& operator=(NativeMachine&&) = delete;
    ~NativeMachine() override { native_cpu_detach(); }

    void run_pass() override { step(kNoLimit); }

    void run_until(std::uint64_t time_ns) override {
        while (now_ns() < time_ns) {
            step(time_ns);
        }
    }

    [[nodiscard]] std::uint64_t next_due_ns() const override {
        const bool pass_due = hardware().cpu() != Cpu::waiting || hardware().event_pending();
        return pass_due ? now_ns() : hardware().next_due_ns();
    }

    [[nodiscard]] std::unique_ptr<Snapshot> save() const override {
        const bool legal = !in_pass_ && !hardware().closed();
        if (!legal) {
            hardware().fault();
        }
        return std::make_unique<MachineSnapshot>(legal ? name_ : nullptr, hardware(),
                                                 firmware_bytes());
    }

    void restore(const Snapshot& snapshot) override {
        const auto* const own = dynamic_cast<const MachineSnapshot*>(&snapshot);
        if (own == nullptr || own->name() != name_ || in_pass_ || hardware().closed()) {
            hardware().fault();
            return;
        }
        hardware().restore(own->device());
        std::ranges::copy(own->firmware(), firmware_bytes().begin());
    }

    [[nodiscard]] native_answer access(Access access) noexcept {
        const bool happened = hardware().access(access, *scheduler_, *this);
        return {.value = happened ? access.value : 0,
                .cpu_restarted = hardware().cpu() == Cpu::started};
    }

  private:
    [[nodiscard]] static std::span<std::byte> firmware_bytes() {
        const firmware_memory memory = firmware_state();
        return {static_cast<std::byte*>(memory.data), memory.size};
    }

    void step(std::uint64_t limit_ns) {
        in_pass_ = true;
        run_step(limit_ns);
        in_pass_ = false;
    }

    /// The start sequence or one pass. A CPU restart ends it, and so does a wait
    /// that reaches `limit_ns`.
    void run_step(std::uint64_t limit_ns) {
        switch (hardware().cpu()) {
            case Cpu::started:
                run_start_sequence();
                return;
            case Cpu::waiting:
                if (!wait_for_event(limit_ns)) {
                    return;
                }
                break;
            case Cpu::running:
                // BEH-01: what is due now comes before the pass.
                hardware().settle();
                if (hardware().cpu() == Cpu::started) {
                    return;
                }
                break;
        }
        run_firmware_pass();
    }

    void run_start_sequence() {
        std::ranges::fill(firmware_bytes(), std::byte{state_fill_});
        hardware().begin_start_sequence();
        native_cpu_start(this);
    }

    void run_firmware_pass() {
        hardware().begin_pass();
        const bool handled = native_cpu_pass(this);
        if (hardware().cpu() == Cpu::started) {
            return;  // The cpu_start in the record ends the pass.
        }
        hardware().end_pass();
        if (!handled) {
            hardware().begin_wait();
        }
    }

    /// False if a CPU restart ended the wait, or if `limit_ns` came first.
    [[nodiscard]] bool wait_for_event(std::uint64_t limit_ns) {
        while (now_ns() < limit_ns) {
            hardware().settle();
            if (hardware().cpu() == Cpu::started) {
                return false;
            }
            if (hardware().event_pending()) {
                hardware().end_wait();
                return true;
            }
            // No pass comes at this time, so the next arrival does. What it raises ends the
            // wait before another one, because it comes next by BEH-01.
            if (!hardware().start_next_frame()) {
                hardware().advance_to(std::min(limit_ns, hardware().next_due_ns()));
            }
        }
        return false;
    }

    Scheduler* scheduler_;
    std::uint8_t state_fill_;
    bool in_pass_ = false;
    Name name_ = std::make_shared<const char>();
};

}  // namespace

std::unique_ptr<Machine> make_machine(Profile profile, const PowerOn& options, Observer& observer,
                                      Scheduler& scheduler) {
    return std::make_unique<NativeMachine>(profile, options, observer, scheduler);
}

}  // namespace nic

native_answer native_machine_access(void* machine, std::uint32_t address, std::uint32_t value,
                                    bool write) noexcept {
    return static_cast<nic::NativeMachine*>(machine)->access(
        {.address = address, .value = value, .write = write});
}
