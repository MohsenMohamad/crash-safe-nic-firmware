#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <string_view>
#include <vector>

#include "host/checks/spec.hpp"
#include "host/reference/ring.hpp"
#include "host/reference/settings.hpp"
#include "interface/observation.hpp"
#include "interface/testbench.hpp"

namespace rehearsal {

/// What is wrong with the card or the firmware, by the names of
/// docs/verification/detectors.md, or in a few words for a sample of a check that no row
/// needs.
struct Habits {
    std::string_view defect;
    /// Chooses the freedoms of docs/verification/stage-2.md and stage-3.md. 0 is the plainest
    /// way.
    std::uint64_t seed = 0;
    /// The part of stage 3 that both have.
    std::uint32_t part = 0;
    /// That of the card if it is ahead of the firmware, otherwise 0.
    std::uint32_t card_part = 0;
    /// The one freedom that a test wants to see, whatever the seed is.
    std::optional<std::string_view> freedom = std::nullopt;
    /// Replaces the answers of `peek`, by offset and right value.
    std::function<std::uint32_t(std::uint32_t, std::uint32_t)> answer = nullptr;

    [[nodiscard]] bool card_coalesces() const { return part >= 3 || card_part >= 3; }
};

/// The rest of the card, as the queues see it.
class Surroundings {
  public:
    Surroundings() = default;
    Surroundings(const Surroundings&) = delete;
    Surroundings& operator=(const Surroundings&) = delete;
    Surroundings(Surroundings&&) = delete;
    Surroundings& operator=(Surroundings&&) = delete;
    virtual ~Surroundings() = default;

    struct Level {
        std::uint32_t offset;
        std::uint32_t value;
    };

    [[nodiscard]] virtual std::uint64_t now_ns() const = 0;
    [[nodiscard]] virtual bool link_up() const = 0;
    [[nodiscard]] virtual std::uint32_t link_rate() const = 0;
    [[nodiscard]] virtual bool reset_requested() const = 0;
    /// The two values of the queue in the active bank.
    [[nodiscard]] virtual nic::reference::Coalescing coalescing(std::uint32_t queue) const = 0;
    virtual void record(nic::Observed kind, std::uint32_t address, std::uint32_t value,
                        std::uint64_t guest) = 0;
    /// Records the levels and sets the bit of the queue.
    virtual void queue_changed(std::uint32_t queue, const std::vector<Level>& levels) = 0;
    /// The control queue has read a command.
    virtual void fill_slot(std::span<const std::uint8_t> bytes) = 0;
    /// This frame needs its generation no longer.
    virtual void release(std::uint32_t frame) = 0;
};

/// Rings, chains, DMA, limiter and wire of the rehearsal, by docs/spec/device-interface.md.
class Engine {
  public:
    static constexpr std::uint64_t kNever = std::numeric_limits<std::uint64_t>::max();

    Engine(const nic::checks::spec::Numbers& numbers, const nic::PowerOn& options,
           const Habits& habits, Surroundings& card);

    // Calls of the test bench
    void set_memory(std::span<const nic::GuestRegion> regions);
    void set_ring(std::uint32_t queue, const nic::RingSetup& ring);
    void ring_doorbell(std::uint32_t queue);
    [[nodiscard]] std::uint16_t next_fetch(std::uint32_t queue) const;
    void finish_dma(std::uint64_t chain, nic::DmaStep step);
    /// What the end of this operation has made due is over, the looks at a ring excepted.
    void finished_dma() { in_finish_ = false; }

    void expire_coalescing(std::uint32_t queue);
    /// The timer that a call has made due acts when the card goes on, not in the call.
    [[nodiscard]] bool expires_later() { return takes("expiry behind the call"); }

    // What the rest of the card tells
    /// COMMIT
    void settings_changed();
    /// START, or RESUME with the indices that the queue has kept.
    void run(std::uint32_t queue, bool resumes);
    void stop(std::uint32_t queue);
    void abort(std::uint32_t queue);
    void release(std::uint32_t queue);
    void force(std::uint32_t queue);
    void set_rate(std::uint32_t queue, std::uint32_t kbit);
    void set_burst(std::uint32_t queue, std::uint32_t bytes);
    void clear_throttled(std::uint32_t queue);
    /// A classification has ended.
    void deliver(std::uint32_t frame, std::uint32_t outcome, std::vector<std::uint8_t> bytes);
    void count_arrival() { counters_.add(nic::reference::Counter::rx_received); }
    /// CC_DONE for the command of the control queue.
    void complete_command(std::uint8_t status);

    [[nodiscard]] bool all_disabled() const;
    [[nodiscard]] bool holds(std::uint32_t frame) const;
    [[nodiscard]] std::optional<std::uint32_t> register_value(std::uint32_t queue,
                                                              std::uint32_t offset) const;
    [[nodiscard]] std::uint32_t counter(std::uint32_t number) const {
        return counters_.value(static_cast<nic::reference::Counter>(number));
    }

    /// The next thing that is due by itself. Ends of operations and of frames come before the
    /// choice of the wire, and that comes before the timers, of which the limiter is one.
    enum class Kind : std::uint8_t { operation, left, wire, limiter, coalescing };
    struct Due {
        std::uint64_t time_ns = kNever;
        Kind kind = Kind::operation;
        std::uint32_t queue = 0;
        std::uint64_t chain = 0;
        nic::DmaStep step = nic::DmaStep::data;
        bool fenced = false;
    };
    [[nodiscard]] static Due earlier(const Due& a, const Due& b);
    [[nodiscard]] Due next_of(std::uint32_t queue) const;
    [[nodiscard]] Due next_due() const;
    void apply(const Due& due);

  private:
    using Bytes = std::vector<std::uint8_t>;
    struct Operation {
        std::uint64_t begin_ns = 0;
        std::uint64_t end_ns = 0;
        bool over = false;
    };
    struct Chain {
        std::uint64_t number = 0;
        std::uint16_t index = 0;  ///< In the available ring.
        nic::reference::Chain content;
        std::shared_ptr<const std::vector<nic::GuestRegion>> memory;
        std::array<std::optional<Operation>, 4> operations;
        std::optional<std::uint32_t> frame;
        Bytes bytes;
        nic::reference::End end = nic::reference::End::completed;
        bool link_at_limiter = false;
        bool ready = false;
        bool worked = false;
        std::uint8_t status = 0;

        [[nodiscard]] std::uint64_t frame_bytes() const;
        [[nodiscard]] std::uint32_t used_length() const;
        [[nodiscard]] const std::optional<Operation>& operation(nic::DmaStep step) const {
            return operations.at(static_cast<std::size_t>(step));
        }
    };
    struct Queue {
        nic::reference::Direction direction = nic::reference::Direction::receive;
        std::uint32_t state = 0;
        std::uint32_t error = 0;
        nic::RingSetup ring;
        std::uint16_t next = 0;
        std::uint16_t used = 0;
        /// Chains that are used and not reported, when the first of them was used, and the
        /// time at which the test has made the timer due.
        std::uint32_t unreported = 0;
        std::uint64_t first_used_ns = 0;
        std::uint64_t expired_ns = kNever;
        /// A timer that a card with M-01 has not cancelled.
        std::uint64_t stale_ns = kNever;
        /// Reads of avail.flags that are due now and have not happened yet.
        std::uint32_t late_reads = 0;
        std::deque<Chain> chains;
        std::uint32_t rate = 0;
        std::uint32_t burst = nic::checks::spec::kStartBurst;
        nic::reference::Bucket bucket;
        bool throttled = false;
        /// The link when the next frame came to the limiter.
        std::optional<bool> link_at_limiter;
        /// The length of the frame that waits for tokens.
        std::optional<nic::reference::Chain> held;
        /// The queue looks at its ring at this time, but not in the call that is open.
        bool looks_later = false;
    };

    [[nodiscard]] bool has(std::string_view defect) const { return habits_.defect == defect; }
    [[nodiscard]] bool maybe() { return habits_.seed != 0 && (random_() & 1U) != 0; }
    [[nodiscard]] bool takes(std::string_view freedom) {
        return habits_.freedom == freedom || maybe();
    }

    [[nodiscard]] static nic::reference::Memory view(const std::vector<nic::GuestRegion>& regions);
    [[nodiscard]] nic::reference::Look examine(const Queue& queue) const;
    [[nodiscard]] std::size_t places_of(const Queue& queue) const;
    void look(std::uint32_t queue);
    bool passes_limiter(Queue& queue, std::uint64_t bytes);
    void fail(std::uint32_t queue, nic::reference::Cause cause);
    Chain& fetch(std::uint32_t queue, nic::reference::Chain content);
    [[nodiscard]] Due next_operation(std::uint32_t queue) const;
    void end_fenced(const Due& due);
    void end_aborted(std::uint32_t queue, const Chain& chain, nic::DmaStep step);
    void leave(std::uint32_t queue, std::uint32_t state);
    /// Returns whether the queue has reached HALTED.
    bool settle_halted(std::uint32_t queue);
    void halt(std::uint32_t queue, bool at_command);
    void discard(std::uint32_t queue, std::uint64_t number);
    /// Discards what has nothing under way.
    void discard_idle(std::uint32_t queue);
    [[nodiscard]] bool on_the_wire(const Chain& chain) const {
        return sending_ && sending_->chain == chain.number;
    }
    void begin(std::uint32_t queue, Chain& chain, nic::DmaStep step);
    void end_operation(std::uint32_t queue, Chain& chain, nic::DmaStep step);
    void write(std::uint32_t queue, const Chain& chain, std::uint64_t to,
               std::span<const std::uint8_t> bytes);
    void write_buffers(std::uint32_t queue, const Chain& chain,
                       std::span<const std::uint8_t> bytes);
    void choose_frames(std::uint32_t queue);
    void start_wire();
    void frame_left();
    void return_chains(std::uint32_t queue);
    void end_chain(std::uint32_t queue);
    /// The number of chains that make a notification due, and the time.
    [[nodiscard]] bool enough(std::uint32_t queue) const;
    [[nodiscard]] std::uint64_t timer_ns(std::uint32_t queue) const;
    void count_used(std::uint32_t queue, std::uint16_t flags_before);
    void report(std::uint32_t queue, std::uint16_t flags_before);
    void read_flags(std::uint32_t queue, std::uint16_t flags_before);
    [[nodiscard]] std::uint32_t age_us(const Queue& queue) const;

    nic::checks::spec::Numbers numbers_;
    nic::DmaTiming* timing_;
    nic::Wire* wire_;
    Habits habits_;
    std::mt19937_64 random_;
    Surroundings* card_;
    std::shared_ptr<const std::vector<nic::GuestRegion>> memory_;
    std::vector<Queue> queues_;
    std::uint64_t next_chain_ = 0;
    struct Sending {
        std::uint32_t queue = 0;
        std::uint64_t chain = 0;
        std::uint64_t end_ns = 0;
        Bytes bytes;
    };
    /// An operation that FORCE has fenced. It ends all the same.
    struct Fenced {
        std::uint32_t queue = 0;
        Chain chain;
        nic::DmaStep step = nic::DmaStep::data;
        std::uint64_t end_ns = 0;
    };
    std::vector<Fenced> fenced_;
    bool in_finish_ = false;  ///< An operation ends by a call, and the looks come later.
    std::optional<Sending> sending_;
    std::optional<std::uint32_t> last_served_;
    nic::reference::Counters counters_;
};

}  // namespace rehearsal
