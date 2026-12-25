#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "adapter/guest_memory.hpp"
#include "adapter/split_ring.hpp"
#include "adapter/unique_fd.hpp"
#include "adapter/vhost_message.hpp"

namespace nic {

/// Receives one JSON object for each observed event.
using Recorder = std::function<void(std::string_view)>;

/// The network device of stage 0, for one vhost-user connection. It offers the
/// features and the configuration space of the specification, but no behavior
/// stands behind them: every control command gets OK and changes nothing, every
/// frame uses queue pair 0, and the wire ends at a peer that answers ARP and
/// ping. Everything that arrives over the socket or in guest memory is untrusted.
class FixedDevice {
  public:
    FixedDevice(UniqueFd socket, Recorder record);

    /// What to wait for: the socket and the kick descriptor of each started queue.
    [[nodiscard]] std::vector<int> descriptors() const;

    /// Handles one readable descriptor. False means that the connection is over:
    /// the front-end closed it or broke the protocol.
    [[nodiscard]] bool on_readable(int descriptor);

  private:
    using Handled = std::expected<void, ProtocolError>;

    struct Queue {
        std::uint16_t size = 0;
        std::uint16_t next = 0;
        RingAddresses addresses;
        UniqueFd kick;
        UniqueFd call;
        bool enabled = false;
        /// A bad chain stops the queue until its next SET_VRING_BASE.
        bool failed = false;

        [[nodiscard]] bool host_enabled() const { return enabled && kick.valid(); }  // VHU-03
    };

    /// Reads what the current message still misses. True if it is complete.
    [[nodiscard]] std::expected<bool, ProtocolError> receive();
    [[nodiscard]] Handled handle_message();
    [[nodiscard]] Handled apply(const Message& message);
    [[nodiscard]] Handled set_ring_file(const Message& message);
    [[nodiscard]] Handled set_ring_state(const Message& message);
    [[nodiscard]] Handled set_features(std::uint64_t features);
    [[nodiscard]] Handled send(std::span<const std::uint8_t> reply) const;
    [[nodiscard]] Handled reply_config(ConfigRange range) const;

    void start_if_ready(std::uint32_t index);
    void serve(std::uint32_t index);
    [[nodiscard]] std::expected<void, RingError> serve_transmit(SplitRing& ring, Queue& queue);
    [[nodiscard]] std::expected<void, RingError> serve_control(SplitRing& ring, Queue& queue);
    [[nodiscard]] bool deliver(std::span<const std::uint8_t> frame);
    static void complete(SplitRing& ring, const Queue& queue, const Chain& chain,
                         std::uint32_t written);
    void fail(std::uint32_t index, std::string_view cause);

    UniqueFd socket_;
    Recorder record_;
    std::vector<std::uint8_t> received_;
    std::vector<UniqueFd> received_files_;

    GuestMemory memory_;
    std::array<Queue, kQueueCount> queues_;
    /// VHU-06: the driver is ready once all queues were host-enabled.
    bool driver_ready_ = false;
    bool supported_ = false;
};

}  // namespace nic
