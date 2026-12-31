#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "host/checks/suite.hpp"
#include "host/random/commands.hpp"
#include "host/random/operation.hpp"
#include "host/random/random.hpp"
#include "interface/observation.hpp"
#include "interface/testbench.hpp"

namespace nic::random {

/// Groups of operations that a seed can leave out.
enum class Family : std::uint8_t {
    rx_mode,
    mac_table,
    mac_address,
    vlan,
    pairs,
    rss,
    coalescing,
    unknown_codes,
    frames,
    link,
    config,
    raised_events,
    lost_events,
    old_generation,
    clock_steps,
    // Only for a card with queues.
    receive_buffers,
    transmit,
    ring_damage,
    queue_stops,
    resets,
    stuck_dma,
    early_dma,
    quiet_rings,
    // Only for a card with coalescing.
    expired_timers,
};
inline constexpr std::uint32_t kFamilies = 24;
/// How many of them a card without coalescing has.
inline constexpr std::uint32_t kFamiliesOfQueues = 23;
/// How many of them a card without queues has.
inline constexpr std::uint32_t kFamiliesWithoutQueues = 15;

inline constexpr std::uint64_t kUs = 1'000;
inline constexpr std::uint64_t kMs = 1'000'000;

/// What holds for all episodes of a seed.
struct Traits {
    std::uint32_t illegal_percent = 0;  ///< 0, 10 or 30.
    bool near_wrap = false;             ///< TIME_US, TBL_GEN, CC_SEQ or the rings.
    std::uint32_t left_out = 0;         ///< One bit for each family.

    [[nodiscard]] bool has(Family family) const;
};
/// `30% illegal, near a wrap, without link and frames`
[[nodiscard]] std::string to_string(const Traits& traits);

/// Draws episodes. An operation is drawn when the one before it is over, because its
/// weight depends on the state of the card.
class Generator {
  public:
    Generator(std::uint64_t seed, Profile profile, Scope scope = Scope::settings);

    [[nodiscard]] const Traits& traits() const { return traits_; }

    /// Starts the next episode, and draws how many operations it has.
    Beginning begin();
    [[nodiscard]] std::uint64_t length() const { return length_; }

    /// The next operation of this episode, for the state that the checks follow.
    Operation next(const checks::Suite& state);

  private:
    enum class Kind : std::uint8_t {
        command,
        frame,
        link,
        config,
        raise,
        lose,
        hold,
        wait,
        // With queues. A command is then a chain, too.
        buffers,
        transmit,
        damage,
        enable,
        doorbell,
        quiet,
        reset,
        start,
        stick,
        finish,
        expire,
    };
    static constexpr std::size_t kKinds = 19;
    using Weights = std::array<Random::Weighted<Kind>, kKinds>;
    [[nodiscard]] std::uint64_t draw_features();
    std::uint32_t feature_to_leave_out();
    void collect_commands(std::uint64_t features);
    [[nodiscard]] Kind kind(const checks::Suite& state);
    CommandChoice next_limit();
    [[nodiscard]] ByteString command(const checks::Suite& state);
    [[nodiscard]] SendFrame frame(const checks::Suite& state);
    [[nodiscard]] SetLink link(bool is_up);
    [[nodiscard]] Action raise();
    [[nodiscard]] Action action(Kind kind, const checks::Suite& state);
    [[nodiscard]] std::uint64_t run_time(Kind kind);
    [[nodiscard]] Operation choose(const checks::Suite& state);
    void place(Operation& operation, const checks::Suite& state);

    // The operations of a card with queues, in generator_queues.cpp.
    [[nodiscard]] RingPlan rings();
    /// For a kind that a card without queues has too.
    [[nodiscard]] static std::uint32_t factor(Kind kind, bool up, bool stuck,
                                              std::uint32_t traffic);
    void weigh_queues(Weights& kinds, const checks::Suite& state) const;
    [[nodiscard]] Action queue_action(Kind kind, const checks::Suite& state);
    [[nodiscard]] OfferChains control_chain(const checks::Suite& state);
    [[nodiscard]] OfferChains receive_chains(const checks::Suite& state);
    [[nodiscard]] OfferChains transmit_chains();
    [[nodiscard]] OfferChains damaged_chain(const checks::Suite& state);
    [[nodiscard]] std::vector<Piece> split(std::uint32_t size, bool writable, std::size_t most);
    [[nodiscard]] SetEnable enable(const checks::Suite& state);
    [[nodiscard]] Action finish(const checks::Suite& state);
    [[nodiscard]] std::optional<Operation> to_deadline(const checks::Suite& state);
    [[nodiscard]] std::optional<Operation> race(const checks::Suite& state);
    /// With coalescing.
    [[nodiscard]] ExpireCoalescing expire(const checks::Suite& state);
    [[nodiscard]] std::optional<Operation> meet_timer(const checks::Suite& state);
    [[nodiscard]] std::optional<Operation> bring_chain(const checks::RingView::Chain& chain,
                                                       std::optional<std::uint64_t> used_ns,
                                                       std::uint64_t due_ns) const;
    [[nodiscard]] std::optional<Operation> bring_timer(std::uint32_t queue,
                                                       std::optional<std::uint64_t> used_ns);
    [[nodiscard]] std::optional<Operation> wait_until(std::uint64_t time_ns) const;
    [[nodiscard]] DmaStep step();
    [[nodiscard]] std::uint32_t any_queue();

    Random random_;
    Profile profile_;
    Scope scope_;
    std::uint32_t ring_entries_ = 0;
    /// TIME_US at the power-on, and the time at the end of the last operation. The record
    /// may end before it.
    std::uint32_t begin_us_ = 0;
    std::uint64_t now_ns_ = 0;
    Traits traits_;
    /// The commands of this episode, by its features and the families of the seed.
    std::vector<CommandChoice> legal_;
    std::vector<CommandChoice> illegal_;
    /// Every illegal one at each of its limits, and how often the seed has drawn it.
    std::vector<CommandChoice> limits_;
    std::map<CommandChoice, std::uint32_t> drawn_;
    std::uint64_t length_ = 0;
    /// The features whose turn to be left out has not come yet.
    std::vector<std::uint32_t> to_leave_out_;
    std::uint64_t next_id_ = 0;
};

}  // namespace nic::random
