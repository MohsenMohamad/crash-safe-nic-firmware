#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "host/checks/suite.hpp"
#include "host/random/commands.hpp"
#include "host/random/operation.hpp"
#include "host/random/random.hpp"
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
};
inline constexpr std::uint32_t kFamilies = 15;

/// What holds for all episodes of a seed.
struct Traits {
    std::uint32_t illegal_percent = 0;  ///< 0, 10 or 30.
    bool near_wrap = false;             ///< TIME_US, TBL_GEN or CC_SEQ begins near its end.
    std::uint32_t left_out = 0;         ///< One bit for each family.

    [[nodiscard]] bool has(Family family) const;
};
/// `30% illegal, near a wrap, without link and frames`
[[nodiscard]] std::string to_string(const Traits& traits);

/// Draws episodes. An operation is drawn when the one before it is over, because its
/// weight depends on the state of the card.
class Generator {
  public:
    Generator(std::uint64_t seed, Profile profile);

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
    };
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
    void place(Operation& operation, const checks::Suite& state);

    Random random_;
    Profile profile_;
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
