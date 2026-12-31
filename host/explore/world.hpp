#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "host/checks/invariants.hpp"
#include "host/checks/reachability.hpp"
#include "host/explore/firmware_words.hpp"
#include "host/explore/follower.hpp"
#include "host/explore/guest.hpp"
#include "host/explore/openings.hpp"
#include "host/explore/path.hpp"
#include "host/explore/plan.hpp"
#include "host/explore/subject.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"

namespace nic::explore {

/// 128 bits, so that two different states of a run do not meet by chance.
struct Key {
    std::uint64_t first = 0;
    std::uint64_t second = 0;

    auto operator<=>(const Key&) const = default;
};

/// The reduced system of docs/verification/plan.md, *Exhaustive small profile*: card, driver
/// and judges. It does one step at a time, can go back, and knows which events can come next.
class World final : private Observer, private Scheduler, private DmaTiming {
  public:
    World(const Plan& plan, const MakeSubject& make);

    struct Saved;
    [[nodiscard]] std::shared_ptr<const Saved> save() const;
    void restore(const Saved& saved);

    /// A key has the numbers that the judges give to settings in the order in which they see
    /// them. This makes every order of the changes once, so that workers which are forked
    /// behind it use the same numbers.
    void learn_settings();
    /// The key of the judges behind settings that no run has. New ones get the next number, so
    /// a worker can tell whether it has met others.
    [[nodiscard]] std::vector<std::uint32_t> show_unused_settings(std::uint32_t number) const;

    struct Result {
        /// The path ends here with a mistake of the card, or of this program.
        std::optional<std::string> broken;
        /// Where another event could come in this pass, behind all that the step has there.
        std::vector<Choice> openings;
        /// Behind the last event. Two steps from one state with the same value here can go on
        /// in the same ways, and the one with the earlier event in all of them.
        Key middle;
        std::uint64_t done = 0;  ///< The duties that the step did.
        std::uint32_t accesses = 0;
        /// All accesses with their values, without what differs between states with equal keys.
        std::uint64_t accesses_hash = 0;
    };
    /// Does a step from the present state. `every_access` turns off the reduction of
    /// relevant.hpp.
    Result run(const Step& step, bool every_access = false);

    /// From now on the host only sends and receives.
    void stop_changes();
    /// Whether the firmware runs next without a further event.
    [[nodiscard]] bool pass_is_due() const;
    /// What can happen now beside a pass.
    [[nodiscard]] std::vector<Event> events() const;
    /// Whether the card does this by itself, for INV-3.
    [[nodiscard]] static bool is_of_the_card(const Event& event);

    /// Brings the words of the firmware that name a time to their value in every new state.
    void settle_words();
    [[nodiscard]] Key key() const;
    [[nodiscard]] checks::StateGraph::Facts facts() const;
    /// What is wrong with the times of a new state: they are no part of its key, so they must
    /// be far from everything that the card or the firmware compares them with.
    [[nodiscard]] std::optional<std::string> wrong_times() const;
    /// How far the timer of the card is from its end, if it runs. It is no part of a key.
    [[nodiscard]] std::optional<std::uint32_t> timer_left_us() const;
    [[nodiscard]] std::uint64_t now_ns() const { return machine().now_ns(); }

  private:
    /// The step that runs.
    struct Script {
        const Step* step = nullptr;
        std::size_t next = 0;
        std::uint16_t access = 0;
        bool every_access = false;
        bool starts = false;       ///< The start sequence.
        std::uint64_t values = 0;  ///< Of the accesses that an event could have changed.
        Result result;
    };

    [[nodiscard]] std::optional<std::uint32_t> acts_on(const Observation& entry) const;
    void observe(const Observation& entry) noexcept override;
    void before(const Access& access, Stimulus& stimulus) noexcept override;
    void after(const Access& access, Stimulus& stimulus) noexcept override;
    std::uint64_t latency_ns(std::uint32_t queue, std::uint64_t chain,
                             DmaStep step) noexcept override;

    [[nodiscard]] Machine& machine() const { return subject_->machine(); }
    [[nodiscard]] std::uint32_t control_queue() const { return numbers_.queues() - 1; }
    [[nodiscard]] std::uint32_t queue_register(std::uint32_t queue, std::uint32_t offset) const;
    [[nodiscard]] std::uint32_t now_us() const;
    [[nodiscard]] bool collects(std::uint32_t queue) const;

    /// The events that can come between two accesses. Not the deadlines, which are words of the
    /// firmware: it may hold them in a register now.
    [[nodiscard]] std::vector<Event> stimuli() const;
    [[nodiscard]] bool can_lose(std::uint32_t event) const;
    [[nodiscard]] bool is_old(std::uint32_t queue) const;
    [[nodiscard]] std::uint32_t host_state() const { return machine().peek(REG_HOST_STATE); }
    /// Whether this frame has to leave before anything else happens in its chain.
    [[nodiscard]] static bool leaves(const Follower::Chain& chain);
    /// Whether the end of a frame on the wire ends the wait of the firmware.
    [[nodiscard]] bool wire_wakes() const;
    [[nodiscard]] bool is_possible(const HostChange& change) const;
    [[nodiscard]] std::uint8_t queue_of(const HostChange& change) const;
    void add_finishes(std::uint32_t queue, std::vector<Event>& events) const;

    void apply(const Event& event, Stimulus& card);
    void make(const HostChange& change, Stimulus& card);
    void start_driver(Stimulus& card);
    /// Lets the frames on the wire leave, while the firmware waits.
    void settle_wire();
    void grow_old();
    void offer_command(const HostChange& change, Stimulus& card);
    void execute_prefix();
    void come_to_rest();
    void show_states();
    /// The driver has nothing in the rings any more.
    void forget_rings();
    void judge();
    [[nodiscard]] Key key_with(std::uint64_t extra, bool with_firmware) const;

    Plan plan_;
    checks::spec::Numbers numbers_;
    Guest guest_;
    Follower follower_;
    checks::Invariants rules_;
    std::uint32_t changes_ = 0;
    std::uint32_t losses_ = 0;
    std::uint32_t armed_ = 0;  ///< The events whose next change is lost.
    /// The events that had a change since the last access of the pass, for `can_lose`.
    std::uint32_t raised_ = 0;
    std::vector<std::uint8_t> commands_;  ///< Offered and not returned, by their number.
    std::uint32_t ages_ = 0;
    std::uint32_t arriving_ = 0;  ///< Frames that the card has not looked at.
    /// For each queue: chains in the available ring that the card has not fetched yet, or has
    /// discarded and fetches again.
    std::vector<std::uint32_t> backlog_;
    /// The queues whose coalescing timer is due and has not notified yet.
    std::uint32_t expired_ = 0;
    bool started_ = false;

    std::unique_ptr<Subject> subject_;
    std::unique_ptr<FirmwareWords> words_;
    Openings openings_;
    Script script_;
};

struct World::Saved {
    std::unique_ptr<const Snapshot> machine;
    std::vector<std::byte> memory;
    Follower follower;
    checks::Invariants rules;
    std::uint32_t changes = 0;
    std::uint32_t losses = 0;
    std::uint32_t armed = 0;
    std::vector<std::uint8_t> commands;
    std::uint32_t ages = 0;
    std::uint32_t arriving = 0;
    std::vector<std::uint32_t> backlog;
    std::uint32_t expired = 0;
    bool started = false;
};

}  // namespace nic::explore
