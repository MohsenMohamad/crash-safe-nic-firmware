#pragma once

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "adapter/virtio.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"
#include "model/tests/frames.hpp"
#include "model/tests/guest.hpp"
#include "model/tests/recording.hpp"

namespace nic {

// Of Q_CMD.
constexpr std::uint32_t kStartCommand = 1;
constexpr std::uint32_t kStop = 2;
constexpr std::uint32_t kAbort = 3;
constexpr std::uint32_t kResume = 4;
constexpr std::uint32_t kRelease = 5;
constexpr std::uint32_t kForce = 6;

// Of Q_STATE.
constexpr std::uint32_t kDisabled = 0;
constexpr std::uint32_t kRun = 1;
constexpr std::uint32_t kStopping = 2;
constexpr std::uint32_t kAborting = 3;
constexpr std::uint32_t kHalted = 4;
constexpr std::uint32_t kError = 5;

constexpr std::uint64_t kStuck = DmaTiming::STUCK;

/// Latencies by the number of the chain. Everything else takes 1 µs.
class Latencies final : public DmaTiming {
  public:
    void set(std::uint64_t chain, DmaStep step, std::uint64_t latency_ns) {
        latencies_[{chain, step}] = latency_ns;
    }
    /// For every operation that set() does not name.
    void set_all(std::uint64_t latency_ns) { others_ = latency_ns; }

    [[nodiscard]] std::uint64_t latency_ns(std::uint32_t /*queue*/, std::uint64_t chain,
                                           DmaStep step) noexcept override {
        const auto found = latencies_.find({chain, step});
        return found == latencies_.end() ? others_ : found->second;
    }

  private:
    std::map<std::pair<std::uint64_t, DmaStep>, std::uint64_t> latencies_;
    std::uint64_t others_ = DEFAULT_NS;
};

/// The frames that have left.
class Cable final : public Wire {
  public:
    struct Sent {
        std::uint64_t time_ns = 0;
        Frame frame;
        bool operator==(const Sent&) const = default;
    };

    void sent(std::uint64_t time_ns, std::span<const std::byte> frame) noexcept override {
        Frame copy(frame.size());
        std::ranges::copy(frame, std::as_writable_bytes(std::span{copy}).begin());
        frames.push_back({.time_ns = time_ns, .frame = std::move(copy)});
    }

    std::vector<Sent> frames;
};

/// An entry about a queue. `guest` is the number of a chain or a guest address.
inline Entry about(std::uint64_t time_ns, Observed kind, std::uint32_t queue,
                   std::uint32_t value = 0, std::uint64_t guest = 0) {
    return {.time_ns = time_ns, .kind = kind, .address = queue, .value = value, .guest = guest};
}
inline Entry dma_begin(std::uint64_t time_ns, std::uint32_t queue, std::uint64_t chain,
                       DmaStep step) {
    return about(time_ns, Observed::dma_begin, queue, std::to_underlying(step), chain);
}
inline Entry dma_end(std::uint64_t time_ns, std::uint32_t queue, std::uint64_t chain,
                     DmaStep step) {
    return about(time_ns, Observed::dma_end, queue, std::to_underlying(step), chain);
}

/// A device whose driver is ready: every queue has a ring of 8 entries and is host-enabled.
/// No queue has been started.
struct Traffic {
    static constexpr std::uint16_t RING = 8;
    static constexpr std::uint32_t HEADER = sizeof(virtio::NetHeader);

    explicit Traffic(Profile profile, std::uint16_t base = 0)
        : primary{profile == Profile::primary} {
        PowerOn options;
        options.timing = &latencies;
        options.wire = &cable;
        device = make_device(profile, options, recording);
        device->set_memory(std::array{ram.region()});
        for (std::uint32_t queue = 0; queue < queues(); ++queue) {
            rings.emplace_back(ram, GuestRam::BASE + (queue * DriverRing::BYTES), RING, base);
            device->set_ring(queue, rings.back().setup());
            device->set_host_enable(queue, true);
        }
        device->set_driver_ok(0);
        static_cast<void>(recording.take());
    }

    [[nodiscard]] std::uint32_t queues() const { return primary ? 9 : 5; }
    [[nodiscard]] std::uint32_t control() const { return queues() - 1; }
    [[nodiscard]] std::uint32_t places() const { return primary ? 8 : 2; }
    /// Of a frame on the wire.
    [[nodiscard]] std::uint64_t wire_ns(std::uint64_t bytes) const {
        const std::uint64_t bits = 8 * bytes;
        return primary ? (bits + 9) / 10 : bits;
    }

    [[nodiscard]] std::uint64_t now() const { return device->now_ns(); }
    [[nodiscard]] std::uint32_t peek(std::uint32_t queue, std::uint32_t offset) const {
        return device->peek(queue_at(queue, offset) - REGISTER_BASE);
    }
    [[nodiscard]] std::uint32_t counter(std::uint32_t number) const {
        return device->peek(0x500 + (4 * number));
    }
    /// Returns the time of the command.
    // NOLINTNEXTLINE(modernize-use-nodiscard): many tests do not need it.
    std::uint64_t command(std::uint32_t queue, std::uint32_t code) const {
        const std::uint64_t time = now();
        device->write(queue_at(queue, REG_Q_CMD), code);
        return time;
    }
    // NOLINTNEXTLINE(modernize-use-nodiscard): the same.
    std::uint64_t start(std::uint32_t queue) const { return command(queue, kStartCommand); }
    [[nodiscard]] std::uint32_t state(std::uint32_t queue) const {
        return peek(queue, REG_Q_STATE);
    }
    void write(std::uint32_t queue, std::uint32_t offset, std::uint32_t value) const {
        device->write(queue_at(queue, offset), value);
    }
    void run(std::uint64_t time_ns) const { device->run_until(now() + time_ns); }
    /// Also applies what is due at `time_ns`.
    void run_through(std::uint64_t time_ns) const { device->run_until(time_ns + 1); }

    /// A part of guest memory that nothing uses yet.
    [[nodiscard]] std::uint64_t place(std::uint64_t bytes) {
        return std::exchange(next_place, next_place + bytes);
    }
    /// Offers a chain of one readable buffer and returns the address of that buffer.
    std::uint64_t offer_readable(std::uint32_t queue, std::span<const std::uint8_t> bytes) {
        const std::uint64_t address = place(bytes.size());
        ram.write(address, bytes);
        offer(queue, {{.address = address, .length = static_cast<std::uint32_t>(bytes.size())}});
        return address;
    }
    /// Offers a frame behind its header and returns the address of the frame.
    std::uint64_t offer_frame(std::uint32_t queue, const Frame& frame) {
        return offer_readable(queue, joined(Frame(HEADER), frame)) + HEADER;
    }
    std::uint64_t offer_writable(std::uint32_t queue, std::uint32_t bytes) {
        const std::uint64_t address = place(bytes);
        offer(queue, {{.address = address, .length = bytes, .flags = kWrite}});
        return address;
    }
    /// Returns the address of the status byte.
    std::uint64_t offer_command(std::span<const std::uint8_t> bytes) {
        const std::uint64_t address = place(bytes.size() + 1);
        ram.write(address, bytes);
        const std::uint64_t status = address + bytes.size();
        offer(control(), {{.address = address, .length = static_cast<std::uint32_t>(bytes.size())},
                          {.address = status, .length = 1, .flags = kWrite}});
        return status;
    }
    /// Puts the descriptors one behind the other and offers them as one chain.
    void offer(std::uint32_t queue, std::initializer_list<Descriptor> chain) {
        std::uint32_t& next = next_descriptor[queue];
        const auto head = static_cast<std::uint16_t>(next % RING);
        std::size_t left = chain.size();
        for (Descriptor descriptor : chain) {
            const std::uint32_t index = next++ % RING;
            if (--left != 0) {
                descriptor.flags |= kNext;
                descriptor.next = static_cast<std::uint16_t>((index + 1) % RING);
            }
            rings.at(queue).describe(index, descriptor);
        }
        rings.at(queue).offer(head);
    }

    /// What happened since the last call, of these kinds only.
    [[nodiscard]] Entries take(std::initializer_list<Observed> kinds) {
        Entries entries = recording.take();
        std::erase_if(entries, [&](const Entry& entry) {
            return std::ranges::find(kinds, entry.kind) == kinds.end();
        });
        return entries;
    }

    GuestRam ram;
    Latencies latencies;
    Cable cable;
    Recording recording;
    std::unique_ptr<Device> device;
    std::vector<DriverRing> rings;
    bool primary;

    // Where the next buffer and the next descriptor of each queue go.
    std::uint64_t next_place = GuestRam::BASE + (9 * DriverRing::BYTES);
    std::map<std::uint32_t, std::uint32_t> next_descriptor;
};

inline std::string profile_name(const testing::TestParamInfo<Profile>& profile) {
    return profile.param == Profile::primary ? "primary" : "small";
}

class EachTraffic : public testing::TestWithParam<Profile> {
  public:
    Traffic t{GetParam()};
};

}  // namespace nic
