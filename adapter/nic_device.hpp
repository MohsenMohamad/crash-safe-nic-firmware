#pragma once

#include <poll.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "adapter/guest_clock.hpp"
#include "adapter/guest_memory.hpp"
#include "adapter/peer.hpp"
#include "adapter/process_record.hpp"
#include "adapter/split_ring.hpp"
#include "adapter/unique_fd.hpp"
#include "adapter/vhost_message.hpp"
#include "adapter/vhost_socket.hpp"
#include "interface/observation.hpp"
#include "interface/testbench.hpp"

namespace nic {

/// Makes the machine that the process runs. It has the queues of the primary profile.
using MachineFactory =
    std::function<std::unique_ptr<Machine>(const PowerOn& options, Observer& observer)>;

/// The network device with its firmware, for one vhost-user connection: the mapping of
/// docs/spec/host-interface.md between the messages of QEMU and the calls of Stimulus. The
/// wire ends at a peer that answers ARP and ping. Everything that arrives over the socket or
/// in guest memory is untrusted.
///
/// The machine runs under the guest clock, in advance() only. So nothing that the guest does
/// comes in the middle of a step.
class NicDevice final : private Observer, private Wire {
  public:
    /// Powers the device on. `now_ns` is monotonic time, as in every other call. The capture
    /// gets every frame at the cable and must outlive the device.
    NicDevice(const MachineFactory& make, LineSink sink, std::uint64_t now_ns,
              Capture* capture = nullptr);

    void connect(UniqueFd socket);

    /// What to wait for, in the order in which it has to be served: the kick descriptor of each
    /// queue that is on, and then the socket, because a message can close the others.
    [[nodiscard]] std::vector<pollfd> waits() const;
    /// Serves a descriptor that poll() has found ready. One that is gone is ignored.
    void on_ready(int descriptor);

    /// One step of the clock, and what follows from it.
    void advance(std::uint64_t now_ns);
    /// When advance() is needed next, if nothing else happens.
    [[nodiscard]] std::uint64_t wake_ns() const { return clock_.wake_ns(); }

    /// Writes the last lines.
    void finish();

  private:
    using Handled = std::expected<void, ProtocolError>;

    struct Queue {
        std::uint16_t size = 0;
        std::uint16_t base = 0;     ///< Of the last SET_VRING_BASE.
        bool base_is_next = false;  ///< The queue has not entered RUN since then.
        RingAddresses addresses;    ///< Of the QEMU process.
        bool ring_changed = true;   ///< Since the machine got it.
        UniqueFd kick;
        UniqueFd call;
        bool enabled = false;
        bool on = false;  ///< Host-enabled in the machine.
    };
    /// A memory table with the number of chains that were fetched with it and have not ended.
    struct Memory {
        GuestMemory mapped;
        std::uint32_t chains = 0;
    };

    void observe(const Observation& entry) noexcept override;
    void sent(std::uint64_t time_ns, std::span<const std::byte> frame) noexcept override;
    [[nodiscard]] std::optional<Chain> last_fetched(std::uint32_t queue) const;
    void end_chain(std::uint64_t chain);
    void note_run(std::uint32_t queue);
    static void signal(const Queue& queue);
    void capture_arrival(const Observation& entry);

    [[nodiscard]] Handled on_socket();
    [[nodiscard]] Handled send(std::span<const std::uint8_t> reply);
    [[nodiscard]] Handled on_kick(std::uint32_t index);
    [[nodiscard]] Handled handle(VhostSocket::Incoming& incoming);
    [[nodiscard]] Handled apply(VhostSocket::Incoming& incoming);
    [[nodiscard]] Handled set_features(std::uint64_t features);
    [[nodiscard]] Handled set_memory(std::span<const MemoryRegion> regions,
                                     std::span<const UniqueFd> files);
    [[nodiscard]] Handled set_ring_part(const Message& message);
    [[nodiscard]] Handled set_ring_file(Request request, std::uint32_t index, UniqueFd descriptor);
    [[nodiscard]] Handled reply_config(ConfigRange range);
    [[nodiscard]] Handled update(std::uint32_t index);
    [[nodiscard]] std::optional<RingSetup> translated(std::uint32_t index) const;
    [[nodiscard]] Handled reply_to_stop();

    /// Looks at what a message or a kick has led to, or ends the connection.
    void serve(const Handled& handled);
    void disconnect(ProtocolError reason);
    void send_answers();

    [[nodiscard]] std::uint64_t offered_features() const;
    [[nodiscard]] std::uint16_t next_index(std::uint32_t queue) const;
    [[nodiscard]] std::uint32_t state(std::uint32_t queue) const;
    [[nodiscard]] bool is_stopped(std::uint32_t queue) const;

    LineSink sink_;
    ProcessRecord record_{kQueueCount};

    std::optional<VhostSocket> socket_;
    std::array<Queue, kQueueCount> queues_;
    std::uint64_t features_ = 0;
    /// VHU-02: the firmware has written FW_STATE.
    bool firmware_ready_ = false;
    /// VHU-04: the queue whose GET_VRING_BASE has no reply yet.
    std::optional<std::uint32_t> stopping_;
    std::array<std::uint32_t, kConfigSize / sizeof(std::uint32_t)> config_{};

    // VHU-10. The last one is the present one.
    std::list<Memory> memories_;
    std::map<std::uint64_t, Memory*> chains_;  ///< In flight.

    std::vector<PeerAnswer> answers_;

    Capture* capture_;
    /// Frames on the way to the device, by their number. Only for the capture.
    std::map<std::uint32_t, std::vector<std::uint8_t>> arriving_;

    // Last, because the machine calls the functions above as soon as it exists.
    std::unique_ptr<Machine> machine_;
    SteppedClock clock_;
};

}  // namespace nic
