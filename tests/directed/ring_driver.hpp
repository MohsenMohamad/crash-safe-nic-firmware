#pragma once

#include <algorithm>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string_view>
#include <tuple>
#include <vector>

#include "bench.hpp"
#include "driver.hpp"
#include "host/checks/check.hpp"
#include "interface/observation.hpp"
#include "interface/testbench.hpp"
#include "rings.hpp"
#include "traffic.hpp"

/// What the rows of docs/verification/stage-3.md have in common.
namespace directed {

// The drops of `frame_end`.
inline constexpr std::uint32_t kNoQueue = 0x106;
inline constexpr std::uint32_t kNoBuffer = 0x107;
inline constexpr std::uint32_t kBufferSize = 0x108;
inline constexpr std::uint32_t kDiscard = 0x109;
inline constexpr std::uint32_t kRingError = 0x10A;

// Queue states
inline constexpr std::uint32_t kDisabled = 0;
inline constexpr std::uint32_t kRun = 1;
inline constexpr std::uint32_t kStopping = 2;
inline constexpr std::uint32_t kAborting = 3;
inline constexpr std::uint32_t kHalted = 4;
inline constexpr std::uint32_t kError = 5;

// The numbers of the counters
inline constexpr std::uint32_t kReceived = 0;
inline constexpr std::uint32_t kDelivered = 1;
inline constexpr std::uint32_t kDropLength = 2;
inline constexpr std::uint32_t kDropLink = 3;
inline constexpr std::uint32_t kDropQueue = 6;
inline constexpr std::uint32_t kDropBufferSize = 8;
inline constexpr std::uint32_t kDiscarded = 9;
inline constexpr std::uint32_t kDropRingError = 10;
inline constexpr std::uint32_t kFetched = 11;
inline constexpr std::uint32_t kSent = 12;
inline constexpr std::uint32_t kWrongLength = 13;
inline constexpr std::uint32_t kSentWithoutLink = 14;
inline constexpr std::uint32_t kDiscardedToSend = 15;

/// How long operations take: 1,000 unless a row says something else for a queue, a step or
/// one chain of a queue.
class Latencies final : public nic::DmaTiming {
  public:
    std::uint64_t normal_ns = DEFAULT_NS;

    void set(std::uint32_t queue, nic::DmaStep step, std::uint64_t latency_ns) {
        steps_[{queue, step}] = latency_ns;
    }
    /// The chain with this place among those of its queue, from 0 on.
    void set(std::uint32_t queue, std::uint64_t place, nic::DmaStep step,
             std::uint64_t latency_ns) {
        chains_[{queue, place, step}] = latency_ns;
    }
    [[nodiscard]] std::uint64_t latency_ns(std::uint32_t queue, std::uint64_t chain,
                                           nic::DmaStep step) noexcept override;

  private:
    std::map<std::tuple<std::uint32_t, nic::DmaStep>, std::uint64_t> steps_;
    std::map<std::tuple<std::uint32_t, std::uint64_t, nic::DmaStep>, std::uint64_t> chains_;
    std::map<std::uint32_t, std::vector<std::uint64_t>> places_;
};

/// The frames at the far end of the cable.
class Cable final : public nic::Wire {
  public:
    struct Frame {
        std::uint64_t time_ns = 0;
        Bytes bytes;
        bool operator==(const Frame&) const = default;
    };
    void sent(std::uint64_t time_ns, std::span<const std::byte> frame) noexcept override;
    [[nodiscard]] const std::vector<Frame>& frames() const { return frames_; }

  private:
    std::vector<Frame> frames_;
};

/// Reads a record with rings. Times count from `from_ns`.
class RingRecord {
  public:
    /// The entries from this time on.
    explicit RingRecord(std::span<const nic::Observation> entries, std::uint64_t from_ns = 0)
        : entries_{std::ranges::lower_bound(entries, from_ns, {}, &nic::Observation::time_ns),
                   entries.end()},
          from_ns_{from_ns} {}

    /// The entries of this kind for a queue.
    [[nodiscard]] std::vector<nic::Observation> of(nic::Observed kind, std::uint32_t queue) const;
    /// Their times.
    [[nodiscard]] std::vector<std::uint64_t> times(nic::Observed kind, std::uint32_t queue) const;
    [[nodiscard]] std::vector<std::uint32_t> values(nic::Observed kind, std::uint32_t queue) const;
    /// The value of `frame_end`. Nothing before it.
    [[nodiscard]] std::optional<std::uint32_t> outcome(std::uint64_t frame) const;
    [[nodiscard]] std::span<const nic::Observation> all() const { return entries_; }
    /// Everything at this time.
    [[nodiscard]] std::span<const nic::Observation> at(std::uint64_t time_ns) const;
    /// How often one of these kinds comes, for every queue.
    [[nodiscard]] std::size_t count(nic::Observed kind) const;

  private:
    std::span<const nic::Observation> entries_;
    std::uint64_t from_ns_;
};

/// *Start S3*: the card of stage 2 at S + 1 ms with rings, every queue enabled, 256 chains in
/// each RX ring and DRIVER_OK.
class RingDriver {
  public:
    struct Setup {
        nic::PowerOn options = {};
        nic::Profile profile = nic::Profile::primary;
        /// What the row changes in the memory before the card gets the rings.
        std::function<void(GuestMemory&)> prepare = [](GuestMemory&) {};
        // GCC warns about a member without an initializer that a `Setup{...}` leaves out.
        // NOLINTBEGIN(readability-redundant-member-init)
        /// Other regions than the one of the page.
        std::vector<GuestMemory::Range> regions = {};
        std::map<std::uint32_t, std::uint16_t> bases = {};
        std::uint32_t without_enable = 0;  ///< A bit for each queue that stays off.
        bool receives = true;              ///< The RX rings are full.
        bool driver_ok = true;
        std::map<std::uint32_t, std::uint64_t> slow_data = {};  ///< Latency of the data by queue.
        // NOLINTEND(readability-redundant-member-init)
    };
    explicit RingDriver(const Setup& setup);
    RingDriver() : RingDriver(Setup{}) {}
    RingDriver(const RingDriver&) = delete;
    RingDriver& operator=(const RingDriver&) = delete;
    RingDriver(RingDriver&&) = delete;
    RingDriver& operator=(RingDriver&&) = delete;
    ~RingDriver() = default;

    [[nodiscard]] Bench& bench() { return bench_; }
    [[nodiscard]] const Bench& bench() const { return bench_; }
    [[nodiscard]] nic::checks::JudgedMachine& card() { return bench_.machine(); }
    [[nodiscard]] GuestMemory& memory() { return memory_; }
    [[nodiscard]] Latencies& latencies() { return latencies_; }
    [[nodiscard]] const std::vector<Cable::Frame>& cable() const { return cable_.frames(); }
    [[nodiscard]] std::uint32_t control() const { return control_; }

    /// The rows begin their record here. `record` counts its times from this moment.
    void mark();
    [[nodiscard]] std::uint64_t marked_ns() const { return marked_ns_; }
    [[nodiscard]] RingRecord record() const { return RingRecord{bench_.entries(), marked_ns_}; }
    /// The same with times from START of this queue.
    [[nodiscard]] RingRecord record_from_start(std::uint32_t queue) const;
    /// When the firmware wrote START, if it did.
    [[nodiscard]] std::optional<std::uint64_t> start_ns(std::uint32_t queue) const;

    void run_for(std::uint64_t time_ns) { card().run_until(card().now_ns() + time_ns); }
    /// Moves to this time after the mark.
    void run_to(std::uint64_t time_ns) { card().run_until(marked_ns_ + time_ns); }
    /// A new driver takes over: it switches every queue off, clears the rings, fills them and
    /// sets DRIVER_OK as at the start. The device must have ended its reset.
    void connect_again(const Setup& setup);
    /// The next chain of a TX queue, without a doorbell.
    void offer(std::uint32_t queue, const Bytes& frame);
    void doorbell(std::uint32_t queue) { card().ring_doorbell(queue); }
    /// A frame that arrives now. Returns its number.
    std::uint64_t receive(const Bytes& frame) { return card().receive(frame, card().now_ns(), 0); }
    /// A command through the control queue. `post` rings the doorbell, and `status` gives the
    /// status byte of the command that was posted last, 0xFF as long as there is none.
    void post(const Bytes& command);
    [[nodiscard]] std::uint32_t status() const;
    /// Both, with 40 ms for the used index.
    std::uint32_t command(const Bytes& command);

    [[nodiscard]] std::uint32_t queue_value(std::uint32_t queue, std::uint32_t offset) {
        return card().peek(REG_QUEUE_BASE + (queue * REG_QUEUE_STRIDE) + offset);
    }
    [[nodiscard]] std::uint32_t counter(std::uint32_t number) {
        return card().peek(0x500 + (4 * number));
    }
    /// The chain with this place among those that the queue has fetched, from 0 on.
    [[nodiscard]] std::uint64_t chain(std::uint32_t queue, std::size_t place) const;
    /// Ends an operation of this chain now.
    void finish_dma(std::uint32_t queue, std::size_t place, nic::DmaStep step) {
        card().finish_dma(chain(queue, place), step);
    }
    [[nodiscard]] const nic::checks::JudgedMachine& card() const { return bench_.machine(); }
    [[nodiscard]] std::uint32_t generation() { return card().peek(REG_TBL_GEN); }

    /// Waits until nothing is open and closes the record. The checks of rings must have had
    /// something to judge, unless the row has no chain.
    enum class Chains : std::uint8_t { some, none };
    void finish(Chains chains = Chains::some);

  private:
    [[nodiscard]] nic::PowerOn connected(nic::PowerOn options);

    GuestMemory memory_;
    Latencies latencies_;
    Cable cable_;
    std::uint32_t control_;
    Bench bench_;
    std::uint64_t marked_ns_ = 0;
    std::map<std::uint32_t, std::uint16_t> heads_;
};

/// The rows of level L2: the same rings, and the test plays the CPU.
class RingDevice {
  public:
    explicit RingDevice(nic::Profile profile = nic::Profile::primary,
                        const nic::PowerOn& options = {});
    RingDevice(const RingDevice&) = delete;
    RingDevice& operator=(const RingDevice&) = delete;
    RingDevice(RingDevice&&) = delete;
    RingDevice& operator=(RingDevice&&) = delete;
    ~RingDevice() = default;

    [[nodiscard]] DeviceBench& bench() { return bench_; }
    [[nodiscard]] const DeviceBench& bench() const { return bench_; }
    [[nodiscard]] nic::checks::JudgedDevice& card() { return bench_.device(); }
    [[nodiscard]] const nic::checks::JudgedDevice& card() const { return bench_.device(); }
    [[nodiscard]] GuestMemory& memory() { return memory_; }
    [[nodiscard]] Latencies& latencies() { return latencies_; }
    [[nodiscard]] const std::vector<Cable::Frame>& cable() const { return cable_.frames(); }

    /// Q_RATE, Q_BURST and START. The record is marked at START.
    void start(std::uint32_t queue, std::uint32_t rate, std::uint32_t burst = 3'036);
    void mark();
    [[nodiscard]] RingRecord record() const { return RingRecord{bench_.entries(), marked_ns_}; }
    void run_for(std::uint64_t time_ns) { card().run_until(card().now_ns() + time_ns); }
    /// Moves to this time after the mark.
    void run_to(std::uint64_t time_ns) { card().run_until(marked_ns_ + time_ns); }
    [[nodiscard]] std::uint32_t read(std::uint32_t queue, std::uint32_t offset) {
        return bench_.read(REG_QUEUE_BASE + (queue * REG_QUEUE_STRIDE) + offset);
    }
    void write(std::uint32_t queue, std::uint32_t offset, std::uint32_t value) {
        bench_.write(REG_QUEUE_BASE + (queue * REG_QUEUE_STRIDE) + offset, value);
    }

  private:
    GuestMemory memory_;
    Latencies latencies_;
    Cable cable_;
    DeviceBench bench_;
    std::uint64_t marked_ns_ = 0;
};

}  // namespace directed
