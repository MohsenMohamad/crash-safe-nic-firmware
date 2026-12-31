#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "host/checks/device_view.hpp"
#include "host/checks/host_view.hpp"
#include "host/checks/spec.hpp"
#include "host/reference/coalescing.hpp"
#include "host/reference/ring.hpp"
#include "host/reference/settings.hpp"
#include "interface/observation.hpp"
#include "interface/testbench.hpp"

namespace nic::checks {

/// Rings, chains, limiter and wire from part 1 of stage 3 on: what the entries say, and
/// what must follow from it by docs/spec/device-interface.md. The rings and buffers are
/// read from guest memory when the device looks at them. Like the other views it follows a
/// wrong card too, and leaves the judgement to the checks.
class RingView {
  public:
    using Bytes = std::vector<std::uint8_t>;

    struct Operation {
        std::uint64_t begin_ns = 0;
        /// The end by its own latency, if the test has told it.
        std::optional<std::uint64_t> own_end_ns;
        std::optional<std::uint64_t> end_ns;
        /// Bytes that `guest_write` entries have shown.
        std::uint64_t written = 0;
        bool without_effect = false;  ///< Its end had NO_EFFECT.
    };

    /// What a received frame finds that has selected a queue.
    enum class Finding : std::uint8_t { chain, not_running, no_buffer, ring_error };
    struct Frame {
        std::uint32_t number = 0;
        std::uint32_t queue = 0;
        std::uint32_t generation = 0;
        Bytes bytes;
        Finding finding = Finding::chain;
        reference::Cause cause = reference::Cause::none;
    };

    /// One buffer of a chain. `after` is what it holds when the chain has ended, and the
    /// device writes the first `touched` bytes.
    struct Piece {
        std::uint64_t address = 0;
        Bytes after;
        std::uint64_t touched = 0;
    };

    struct Chain {
        std::uint64_t number = 0;
        std::uint32_t queue = 0;
        reference::Chain content;
        std::shared_ptr<const reference::Memory> memory;  ///< That of its fetch (VHU-10).
        std::uint16_t index = 0;                          ///< Its place in the available ring.
        std::uint16_t used = 0;                           ///< The index of its used element.
        std::array<std::optional<Operation>, 4> operations;
        std::vector<Piece> pieces;
        std::optional<Frame> frame;  ///< RX
        bool frame_ended = false;    ///< Its `frame_end` has come.
        Bytes bytes;                 ///< TX and control: what the operation `data` has read.
        /// How it ends. A TX frame is decided when it is ready for the wire.
        std::optional<reference::End> end;
        /// Steps 5 and 6 are over, so the return may begin.
        bool worked = false;
        bool ready = false;                    ///< The frame waits for the wire or is on it.
        std::optional<std::uint64_t> left_ns;  ///< When its frame has left the wire.
        bool returned = false;                 ///< The used element is visible.
        bool forced = false;                   ///< Discarded by FORCE, which fences its DMA.
        std::uint64_t discarded_ns = 0;

        [[nodiscard]] const std::optional<Operation>& operation(DmaStep step) const {
            return operations.at(static_cast<std::size_t>(step));
        }
        [[nodiscard]] bool is_over(DmaStep step) const {
            const auto& own = operation(step);
            return own && own->end_ns;
        }
        [[nodiscard]] std::uint64_t frame_bytes() const;
        [[nodiscard]] std::uint32_t used_length() const;
        /// The value of `frame_end` for its frame.
        [[nodiscard]] std::uint32_t outcome() const;
        [[nodiscard]] bool has_data() const {
            return end != reference::End::buffer_size && end != reference::End::tx_length;
        }
    };

    /// What was returned and notified at one time.
    struct Report {
        std::uint64_t time_ns = 0;
        std::uint32_t used = 0;
        /// Moments at which a notification is due, if avail.flags allows it.
        std::uint32_t due = 0;
        std::uint32_t flag_reads = 0;
        std::uint32_t allowed = 0;  ///< Reads that found bit 0 clear.
        std::uint32_t notified = 0;
        /// Why the last one was due.
        reference::Unreported::Reason reason = reference::Unreported::Reason::each_chain;
    };

    /// How a queue leaves RUN and ERROR, until its last chain has gone.
    enum class Leaving : std::uint8_t { none, finish, abort, force };

    struct Queue {
        reference::Direction direction = reference::Direction::receive;
        std::optional<RingSetup> setup;
        /// The base of `setup` counts: the queue has not entered RUN since.
        bool new_base = false;
        reference::Rings rings;  ///< Since START or RESUME.
        std::uint16_t next = 0;
        std::uint16_t used = 0;
        bool throttled = false;
        Leaving leaving = Leaving::none;
        /// The available index as the device read it last, since START.
        std::optional<std::uint16_t> seen;
        /// The available index at START or at the last doorbell in RUN: the chains that the
        /// device must know.
        std::optional<std::uint16_t> announced;
        /// The chain that waits for tokens, as the device has read it. Until its fetch the
        /// queue does not look at its ring (DEV-11).
        std::optional<reference::Chain> waiting;
        std::deque<Chain> chains;  ///< In flight, in the order of their fetch.
        /// Chains that ABORT or FORCE has discarded, as long as one of their operations or
        /// their frame is still under way.
        std::vector<Chain> discarded;
        std::vector<Frame> frames;  ///< They have selected this queue and have no chain yet.
        reference::Bucket bucket;
        /// Chains whose used index is visible, and whose `dma_end` follows at the same time.
        std::vector<std::uint64_t> ending;
        std::uint64_t last_used_ns = 0;  ///< When a used index became visible last.
        Report report;
        std::uint64_t left_ns = 0;  ///< When STOP, ABORT or FORCE came.
        /// When the last chain had gone, so that the queue is HALTED.
        std::optional<std::uint64_t> halted_ns;
        /// Chains that are used and wait for a notification. Before part 3 only those that
        /// were used while the queue was leaving.
        reference::Unreported unreported;
        /// The error that a frame has found, and when.
        std::optional<std::pair<std::uint64_t, reference::Cause>> found_error;
        /// When the device has told ERROR, and with which value of Q_ERR.
        std::optional<std::pair<std::uint64_t, std::uint32_t>> told_error;
    };

    /// A frame whose chain has ended, until its `frame_end`.
    struct Outcome {
        std::uint32_t frame = 0;
        std::uint32_t value = 0;
        std::uint64_t time_ns = 0;
    };

    /// A frame on the wire.
    struct Sending {
        std::uint32_t queue = 0;
        std::uint64_t chain = 0;
        std::uint64_t end_ns = 0;
    };

    /// From part 1 of stage 3 on there are rings, and from part 3 of the card on the coalescing
    /// settings count.
    RingView(const spec::Numbers& numbers, std::uint32_t part, std::uint32_t card_part);

    // What the record does not hold. Each is told before the call takes effect.
    void set_memory(std::span<const GuestRegion> regions);
    void set_ring(std::uint32_t queue, const RingSetup& ring) {
        queues_.at(queue).setup = ring;
        queues_.at(queue).new_base = true;
    }
    void ring_doorbell(std::uint32_t queue, const DeviceView& device);
    /// The latency that the operation got when it started.
    void latency(std::uint64_t chain, DmaStep step, std::uint64_t latency_ns);
    /// The operation ends now.
    void finish_dma(std::uint64_t chain, DmaStep step, const DeviceView& device);
    /// The coalescing timer of the queue is due now, if it runs.
    void expire_coalescing(std::uint32_t queue, const DeviceView& device);
    /// Everything before this time is over. The calls act then.
    void advance(std::uint64_t now_ns, const DeviceView& device);

    void apply(const Observation& entry, const DeviceView& device, const HostView& host);

    /// Whether there is anything to follow.
    [[nodiscard]] bool followed() const { return followed_; }
    /// The time of the last entry or call. Behind it everything that was due has happened.
    [[nodiscard]] std::uint64_t now_ns() const { return now_ns_; }
    [[nodiscard]] const std::vector<Queue>& queues() const { return queues_; }
    /// The queues in which something can become due, as bits: those with a chain or a frame,
    /// with a chain that the device must know, with an error, those that leave RUN, or with a
    /// notification that waits or belongs to this moment. In the others there is nothing to
    /// judge while time passes.
    [[nodiscard]] std::uint32_t busy() const { return busy_; }
    [[nodiscard]] const Chain* chain(std::uint32_t queue, std::uint64_t number) const;
    /// The same for a chain that was discarded.
    [[nodiscard]] const Chain* discarded(std::uint32_t queue, std::uint64_t number) const;
    [[nodiscard]] std::uint64_t next_chain() const { return next_chain_; }
    [[nodiscard]] const std::shared_ptr<const reference::Memory>& memory() const { return memory_; }
    [[nodiscard]] const reference::Counters& counters() const { return counters_; }
    [[nodiscard]] const std::vector<Outcome>& outcomes() const { return outcomes_; }

    /// What the queue finds in its ring now.
    [[nodiscard]] reference::Look look(std::uint32_t queue) const;
    /// The most chains that a TX or control queue may have in flight (DEV-07).
    [[nodiscard]] std::size_t places(std::uint32_t queue) const;
    /// Whether the queue fetches at all: RUN, and no reset is requested.
    [[nodiscard]] static bool fetches(std::uint32_t queue, const DeviceView& device);
    /// Whether a TX or control queue has a chain that it must know and a place for it.
    [[nodiscard]] bool must_look(std::uint32_t queue, const DeviceView& device) const;
    /// When the limiter lets this chain pass, from now on. Nothing if it never does.
    [[nodiscard]] std::optional<std::uint64_t> passes_at(std::uint32_t queue,
                                                         const reference::Chain& chain) const;

    /// When this operation of a chain is visible (DEV-10), if its latencies are told.
    [[nodiscard]] std::optional<std::uint64_t> visible_ns(const Chain& chain, DmaStep step) const;
    /// When ABORT or FORCE discards this chain, as far as it is known (QUE-09).
    [[nodiscard]] std::optional<std::uint64_t> discard_ns(const Chain& chain) const;
    /// The setting that holds for the notifications of this queue.
    [[nodiscard]] reference::Coalescing coalescing(std::uint32_t queue,
                                                   const DeviceView& device) const;
    /// When its coalescing timer is due. It runs only in RUN and ERROR.
    [[nodiscard]] std::optional<std::uint64_t> timer_due_ns(std::uint32_t queue,
                                                            const DeviceView& device) const;
    /// The bytes of the command that the control queue is reading.
    [[nodiscard]] std::optional<Bytes> arriving_command() const;
    /// The frame that is on the wire at this time. The wire chooses when everything of one
    /// time is over.
    [[nodiscard]] std::optional<Sending> sending(const DeviceView& device) const {
        return sending_ || busy_ == 0 ? sending_ : next_sending(device);
    }

    /// The used ring as the device must have left it.
    struct UsedRing {
        std::uint32_t queue = 0;
        std::shared_ptr<const reference::Memory> memory;
        std::uint64_t address = 0;
        Bytes bytes;
    };
    [[nodiscard]] const std::vector<UsedRing>& used_rings() const { return used_rings_; }

    /// What a read of this register gives, for those that no `level` announces: the
    /// counters, Q_INFLIGHT, Q_BYTES, Q_THROTTLED and Q_AGE_US.
    [[nodiscard]] std::optional<std::uint32_t> value(std::uint32_t address, std::uint64_t time_ns,
                                                     const DeviceView& device) const;
    /// Those of one queue.
    struct QueueValues {
        std::uint32_t in_flight = 0;
        std::uint32_t bytes = 0;
        std::uint32_t age_us = 0;
        /// Nothing if the entries leave it open.
        std::optional<std::uint32_t> throttled;
    };
    [[nodiscard]] QueueValues queue_values(std::uint32_t queue, std::uint64_t time_ns,
                                           const DeviceView& device) const;
    /// Whether this TX queue may still look at its ring at this moment, behind the end of an
    /// operation that the test has made. Until then it holds no new frame.
    [[nodiscard]] bool may_still_look(std::uint32_t queue, std::uint64_t time_ns) const {
        return time_ns == now_ns_ && (finished_ & (1U << queue)) != 0;
    }
    /// When the oldest unfinished operation of a queue started.
    [[nodiscard]] std::optional<std::uint64_t> oldest_begin_ns(std::uint32_t queue) const;
    /// Rises with every entry that can change one of them.
    [[nodiscard]] std::uint64_t changes() const { return changes_; }

  private:
    void run(std::uint32_t queue, bool resumes);
    void leave(std::uint32_t queue, Leaving how, const DeviceView& device);
    void discard(const Observation& entry, const DeviceView& device);
    void note_halted(std::uint32_t queue, const DeviceView& device);
    [[nodiscard]] Report& report_of_now(Queue& queue) const;
    void write(const Observation& entry, const DeviceView& device);
    void select(const Observation& entry, const DeviceView& device, const HostView& host);
    void fetch(const Observation& entry, const DeviceView& device);
    static void add_pieces(Chain& chain);
    void begin(const Observation& entry);
    void end(const Observation& entry, const DeviceView& device);
    void complete_command(const Observation& entry);
    void end_chain(const Observation& entry, const DeviceView& device);
    void end_frame(const Observation& entry);
    void level(const Observation& entry);
    void change_coalescing(const DeviceView& device);
    void report(const Observation& entry, const DeviceView& device);
    static void count_written(Queue& queue, const Observation& entry);
    void choose_frames(std::uint32_t queue, const DeviceView& device);
    void settle(const DeviceView& device);
    void remember_used_ring(std::uint32_t queue);
    void write_used(std::uint32_t queue, const Chain& chain, std::size_t offset,
                    std::uint64_t value, std::size_t size);
    [[nodiscard]] Chain* chain(std::uint32_t queue, std::uint64_t number);
    [[nodiscard]] std::optional<Sending> next_sending(const DeviceView& device) const;
    [[nodiscard]] std::optional<std::uint32_t> throttled(std::uint32_t queue,
                                                         const DeviceView& device) const;
    void note_busy();
    [[nodiscard]] bool held(std::uint32_t queue, const DeviceView& device) const;
    void note_waiting(std::uint32_t queue, const DeviceView& device);

    spec::Numbers numbers_;
    bool followed_;
    bool coalesces_;
    std::uint64_t now_ns_ = 0;
    std::shared_ptr<const reference::Memory> memory_;
    std::vector<Queue> queues_;
    std::vector<UsedRing> used_rings_;
    std::uint64_t next_chain_ = 0;
    std::map<std::pair<std::uint64_t, DmaStep>, std::uint64_t> latencies_;
    std::optional<Sending> sending_;
    std::optional<std::uint32_t> last_served_;
    reference::Counters counters_;
    std::vector<Outcome> outcomes_;
    std::uint64_t changes_ = 0;
    std::uint32_t busy_ = 0;
    /// The queues with an operation that the test has ended at this time, without those that
    /// held a frame already.
    std::uint32_t finished_ = 0;
};

}  // namespace nic::checks
