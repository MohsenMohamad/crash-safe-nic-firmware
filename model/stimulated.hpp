#pragma once

#include <cstdint>
#include <span>

#include "interface/testbench.hpp"
#include "model/hardware.hpp"

namespace nic {

/// The part that Device and Machine share: `Interface` with every call of
/// Stimulus passed on to the hardware.
template <class Interface>
class Stimulated : public Interface {
  public:
    Stimulated(Profile profile, const PowerOn& options, Observer& observer)
        : hardware_{profile, options, observer} {}

    [[nodiscard]] std::uint64_t now_ns() const final { return hardware_.now_ns(); }
    void set_link(bool up, std::uint32_t rate_kbit) final { hardware_.set_link(up, rate_kbit); }
    void set_host_enable(std::uint32_t queue, bool enabled) final {
        hardware_.set_host_enable(queue, enabled);
    }
    void set_driver_ok(std::uint64_t negotiated_features) final {
        hardware_.set_driver_ok(negotiated_features);
    }
    void request_reset() final { hardware_.request_reset(); }
    void post_command(std::span<const std::uint8_t> bytes) final { hardware_.post_command(bytes); }
    void post_request(std::span<const std::uint8_t> bytes) final { hardware_.post_request(bytes); }
    std::uint64_t receive(std::span<const std::uint8_t> bytes, std::uint64_t arrival_ns,
                          std::uint64_t classify_ns) final {
        return hardware_.receive(bytes, arrival_ns, classify_ns);
    }
    void read_config() final { hardware_.read_config(); }
    [[nodiscard]] std::uint32_t active_word(std::uint32_t offset) const final {
        return hardware_.active_word(offset);
    }
    void set_memory(std::span<const GuestRegion> regions) final { hardware_.set_memory(regions); }
    void set_ring(std::uint32_t queue, const RingSetup& ring) final {
        hardware_.set_ring(queue, ring);
    }
    void ring_doorbell(std::uint32_t queue) final { hardware_.ring_doorbell(queue); }
    [[nodiscard]] std::uint16_t next_fetch(std::uint32_t queue) const final {
        return hardware_.next_fetch(queue);
    }
    [[nodiscard]] std::uint32_t peek(std::uint32_t offset) const final {
        return hardware_.peek(offset);
    }
    void finish_dma(std::uint64_t chain, DmaStep step) final { hardware_.finish_dma(chain, step); }
    void expire_coalescing(std::uint32_t queue) final { hardware_.expire_coalescing(queue); }
    void hold_old_generation(bool on) final { hardware_.hold_old_generation(on); }
    void set_misuse(std::uint32_t bits) final { hardware_.set_misuse(bits); }
    void raise_event(std::uint32_t event) final { hardware_.raise_event(event); }
    void raise_queue(std::uint32_t queue) final { hardware_.raise_queue(queue); }
    void lose_next(std::uint32_t event) final { hardware_.lose_next(event); }
    void restart_cpu(std::uint32_t cause) final { hardware_.restart_cpu(cause); }
    void close() final { hardware_.close(); }

  protected:
    [[nodiscard]] Hardware& hardware() { return hardware_; }
    [[nodiscard]] const Hardware& hardware() const { return hardware_; }

  private:
    Hardware hardware_;
};

}  // namespace nic
