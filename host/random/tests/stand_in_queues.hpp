#pragma once

#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "host/checks/spec.hpp"
#include "host/random/operation.hpp"
#include "host/random/tests/stand_in.hpp"
#include "host/reference/coalescing.hpp"
#include "host/reference/ring.hpp"
#include "host/reference/settings.hpp"
#include "interface/observation.hpp"
#include "interface/testbench.hpp"

namespace nic::random {

/// What the queues of the stand-in need from the rest of its device half.
class Surroundings {
  public:
    Surroundings() = default;
    Surroundings(const Surroundings&) = delete;
    Surroundings& operator=(const Surroundings&) = delete;
    Surroundings(Surroundings&&) = delete;
    Surroundings& operator=(Surroundings&&) = delete;
    virtual ~Surroundings() = default;

    [[nodiscard]] virtual std::uint64_t now_ns() const = 0;
    [[nodiscard]] virtual bool link_up() const = 0;
    [[nodiscard]] virtual std::uint32_t link_rate() const = 0;
    [[nodiscard]] virtual bool driver_ok() const = 0;
    [[nodiscard]] virtual bool reset_requested() const = 0;

    virtual void record(const Observation& entry) = 0;
    /// QUE-01.
    virtual void change_queue(std::uint32_t queue) = 0;
    virtual void fill_slot(std::span<const std::uint8_t> command) = 0;
    virtual void empty_slot() = 0;
    /// The frame has this outcome, and lets go of its settings.
    virtual void end_frame(std::uint32_t frame, std::uint32_t outcome) = 0;
    /// (0, 0) for the control queue and without coalescing.
    [[nodiscard]] virtual reference::Coalescing coalescing(std::uint32_t queue) const = 0;
};

/// Rings, chains, DMA, limiter and wire of the stand-in, by docs/spec/device-interface.md.
/// It borrows the validation of a chain, the bucket, the counters and the number of
/// unreported chains from the reference model.
class StandInQueues {
  public:
    StandInQueues(const checks::spec::Numbers& numbers, const PowerOn& options, Flaw flaw,
                  Surroundings& card);

    // The host. Each call acts at once.
    void set_memory(std::span<const GuestRegion> regions);
    void set_ring(std::uint32_t queue, const RingSetup& ring) { queues_.at(queue).setup = ring; }
    void set_host_enable(std::uint32_t queue, bool enabled);
    void ring_doorbell(std::uint32_t queue);
    [[nodiscard]] std::uint16_t next_fetch(std::uint32_t queue) const;
    void finish_dma(std::uint64_t chain, DmaStep step);
    void expire_coalescing(std::uint32_t queue);
    /// COA-03: another bank is active.
    void change_settings();
    /// Behind the request no queue looks at its ring.
    void hear_reset();

    // The registers.
    [[nodiscard]] std::uint32_t load(std::uint32_t queue, std::uint32_t offset) const;
    /// Returns false for an illegal command.
    bool store(std::uint32_t queue, std::uint32_t offset, std::uint32_t value);
    [[nodiscard]] bool all_disabled() const;
    [[nodiscard]] std::uint32_t counter(std::uint32_t number) const {
        return counters_.value(static_cast<reference::Counter>(number));
    }
    void count(std::uint32_t number) { counters_.add(static_cast<reference::Counter>(number)); }
    /// Whether a queue takes this command.
    [[nodiscard]] static bool is_legal(std::uint32_t command, std::uint32_t state, bool enabled,
                                       bool driver_ok);

    /// A frame has selected this queue.
    void receive(std::uint32_t queue, std::uint32_t frame, const ByteString& bytes);
    /// CC_DONE.
    void complete_command(std::uint32_t status);

    // Time. What is due next, in the groups of BEH-01.
    enum class Group : std::uint8_t {
        completion,
        look,  ///< The wire and the queues choose behind all completions of a time.
        coalescing,
        limiter,
    };
    struct Due {
        std::uint64_t time_ns = 0;
        Group group = Group::completion;
        auto operator<=>(const Due&) const = default;
    };
    [[nodiscard]] std::optional<Due> next_due() const;
    /// Applies the first one that is due now in this group.
    void apply(Group group);

    /// Everything that can change.
    struct Saved;
    [[nodiscard]] Saved save() const;
    void restore(const Saved& saved);

  private:
    struct Memory {
        std::vector<GuestRegion> regions;
        reference::Memory view;
    };
    struct Operation {
        std::uint64_t chain = 0;
        DmaStep step = DmaStep::data;
        std::uint64_t begin_ns = 0;
        std::uint64_t end_ns = 0;  ///< By its own latency.
    };
    struct Chain {
        std::uint64_t number = 0;
        std::uint16_t index = 0;
        reference::Chain content;
        std::shared_ptr<const Memory> memory;
        reference::End end = reference::End::completed;
        std::optional<std::uint32_t> frame;  ///< RX
        ByteString bytes;
        std::uint8_t status = 0;
        bool read = false;    ///< Its data has moved.
        bool ready = false;   ///< Its frame waits for the wire or is on it.
        bool worked = false;  ///< Steps 5 and 6 are over.
        bool returns = false;
    };
    struct Queue {
        std::uint32_t state = 0;
        std::uint32_t error = 0;
        bool enabled = false;
        RingSetup setup;
        reference::Rings rings;
        std::uint16_t next = 0;
        std::uint16_t used = 0;
        std::uint32_t rate = 0;
        std::uint32_t depth = reference::Bucket::kDepth;
        reference::Bucket bucket;
        bool throttled = false;
        std::optional<reference::Chain> held;  ///< Waits for tokens.
        std::deque<Chain> chains;
        std::vector<Operation> moves;   ///< Data and status.
        std::deque<Operation> returns;  ///< Elements and indices, in their order.
        std::vector<Operation> fenced;
        reference::Unreported unreported;
        bool must_look = false;
    };
    struct Sending {
        std::uint32_t queue = 0;
        std::uint64_t chain = 0;
        std::uint64_t end_ns = 0;
        ByteString bytes;
    };

    [[nodiscard]] bool runs(const Queue& queue) const;
    [[nodiscard]] std::uint32_t number(const Queue& queue) const;
    [[nodiscard]] reference::Direction direction(std::uint32_t queue) const {
        return reference::direction_of(queue, numbers_.pairs);
    }
    [[nodiscard]] std::size_t places(std::uint32_t queue) const;
    void record(Observed kind, std::uint32_t address, std::uint32_t value, std::uint64_t guest = 0);
    void level(std::uint32_t queue, std::uint32_t offset, std::uint32_t value);
    void write_guest(const Memory& memory, std::uint32_t queue, std::uint64_t place,
                     std::span<const std::uint8_t> bytes);

    bool command(std::uint32_t queue, std::uint32_t value);
    void run(std::uint32_t queue, bool resumes);
    void leave(std::uint32_t queue, std::uint32_t state);
    void force(std::uint32_t queue);
    void halt_if_empty(std::uint32_t queue);
    void report_at_halted(std::uint32_t queue);
    /// A notification is due.
    void notify(std::uint32_t queue);
    /// Notifies for the first queue whose time has come. Returns whether there is one.
    bool notify_in_time();
    [[nodiscard]] std::optional<std::uint64_t> timer_due_ns(const Queue& at) const;

    [[nodiscard]] reference::Look look_at(std::uint32_t queue);
    void look(std::uint32_t queue);
    void fail(std::uint32_t queue, reference::Cause cause);
    void fetch(std::uint32_t queue, const reference::Chain& content,
               std::optional<std::uint32_t> frame, const ByteString& bytes);

    [[nodiscard]] Operation begin(std::uint32_t queue, std::uint64_t chain, DmaStep step);
    void start_returns(std::uint32_t queue);
    void choose_frames(std::uint32_t queue);
    void end_move(std::uint32_t queue, const Operation& operation);
    void end_return(std::uint32_t queue);
    void end_chain(std::uint32_t queue);
    void discard(std::uint32_t queue, std::size_t place);
    void discard_idle(std::uint32_t queue);
    void load_wire();
    void leave_wire();
    [[nodiscard]] static std::optional<std::uint64_t> passes_at(const Queue& at, std::uint64_t now);
    /// Returns whether a DMA operation or the frame on the wire has ended.
    bool complete_one();

    checks::spec::Numbers numbers_;
    Flaw flaw_;
    Surroundings* card_;
    DmaTiming* timing_;
    Wire* wire_;
    std::shared_ptr<const Memory> memory_;
    std::vector<Queue> queues_;
    reference::Counters counters_;
    std::uint64_t next_chain_ = 0;
    std::optional<Sending> sending_;
    std::optional<std::uint32_t> last_served_;
    bool wire_must_look_ = false;
};

struct StandInQueues::Saved {
    std::shared_ptr<const Memory> memory;
    std::vector<Queue> queues;
    reference::Counters counters;
    std::uint64_t next_chain = 0;
    std::optional<Sending> sending;
    std::optional<std::uint32_t> last_served;
    bool wire_must_look = false;
};

}  // namespace nic::random
