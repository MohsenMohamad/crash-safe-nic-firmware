#include <cstdint>
#include <memory>

#include "interface/testbench.hpp"
#include "model/hardware.hpp"
#include "model/stimulated.hpp"

namespace nic {
namespace {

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
        hardware().access(access);
        return access;
    }
};

}  // namespace

std::unique_ptr<Device> make_device(Profile profile, const PowerOn& options, Observer& observer) {
    return std::make_unique<BareDevice>(profile, options, observer);
}

}  // namespace nic
