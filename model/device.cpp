#include <cstdint>
#include <memory>

#include "interface/testbench.hpp"
#include "model/hardware.hpp"
#include "model/stimulated.hpp"

namespace nic {
namespace {

/// The test of a Device acts between its own accesses, so nothing has to ask it.
class Unscheduled final : public Scheduler {
  public:
    void before(const Access& /*access*/, Stimulus& /*stimulus*/) noexcept override {}
    void after(const Access& /*access*/, Stimulus& /*stimulus*/) noexcept override {}
};

class BareDevice final : public Stimulated<Device> {
  public:
    using Stimulated::Stimulated;

    [[nodiscard]] std::uint32_t read(std::uint32_t address) override {
        return perform({.address = address}).value;
    }

    void write(std::uint32_t address, std::uint32_t value) override {
        perform({.address = address, .value = value, .write = true});
    }

    void run_until(std::uint64_t time_ns) override {
        if (time_ns < now_ns()) {
            hardware().fault();
            return;
        }
        hardware().advance_to(time_ns);
    }

  private:
    Access perform(Access access) {
        // The test plays the CPU. If the watchdog restarts the CPU at the time of
        // this access, the access is the first one after that start.
        while (!hardware().access(access, unscheduled_, *this)) {
        }
        return access;
    }

    Unscheduled unscheduled_;
};

}  // namespace

std::unique_ptr<Device> make_device(Profile profile, const PowerOn& options, Observer& observer) {
    return std::make_unique<BareDevice>(profile, options, observer);
}

}  // namespace nic
