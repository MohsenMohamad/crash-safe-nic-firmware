#include <algorithm>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>

#include "interface/firmware_port.h"
#include "interface/testbench.hpp"
#include "model/hardware.hpp"
#include "model/native_cpu.h"
#include "model/stimulated.hpp"

namespace nic {
namespace {

constexpr std::uint64_t kNoLimit = std::numeric_limits<std::uint64_t>::max();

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

    [[nodiscard]] native_answer access(Access access) noexcept {
        const bool happened = hardware().access(access, *scheduler_, *this);
        return {.value = happened ? access.value : 0,
                .cpu_restarted = hardware().cpu() == Cpu::started};
    }

  private:
    /// The start sequence or one pass. A CPU restart ends it, and so does a wait
    /// that reaches `limit_ns`.
    void step(std::uint64_t limit_ns) {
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
        const firmware_memory memory = firmware_state();
        std::memset(memory.data, state_fill_, memory.size);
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
