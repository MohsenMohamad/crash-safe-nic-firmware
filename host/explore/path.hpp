#pragma once

#include <compare>
#include <cstdint>
#include <expected>
#include <iosfwd>
#include <string>
#include <string_view>
#include <vector>

/// What the explorer does to the card, in a form that means the same in two states with
/// equal keys.
namespace nic::explore {

/// One thing that happens beside the firmware.
struct Event {
    enum class Kind : std::uint8_t {
        frame,       ///< The driver offers a buffer in `queue`, and a frame for it arrives.
        finish,      ///< The operation `what` (DmaStep) of chain `place` in `queue` ends.
        coalescing,  ///< The coalescing timer of `queue` is due.
        deadline,    ///< The deadline in varying word `what` of the firmware is due.
        change,      ///< The host makes change `what` of the plan.
        lose,        ///< The next event `what` is lost.
        send,        ///< The driver offers a frame in `queue`.
        age,         ///< No operation ends for more than 20 ms.
    };
    Kind kind = Kind::frame;
    std::uint8_t queue = 0;  ///< kWholeCard for a change that concerns all of them.
    /// In the order of the fetches, 0 is the oldest chain. From kFenced on: a chain that FORCE
    /// has given up.
    std::uint8_t place = 0;
    std::uint8_t what = 0;

    static constexpr std::uint8_t kWholeCard = 0xFF;
    static constexpr std::uint8_t kFenced = 0x80;

    auto operator<=>(const Event&) const = default;
};

/// An event right behind an access of a pass. The first access has the number 0.
struct Choice {
    std::uint16_t access = 0;
    Event event;

    auto operator<=>(const Choice&) const = default;
};

/// From one state between two passes to the next one: a pass with its events, or one event
/// without a pass.
struct Step {
    bool pass = false;
    std::vector<Choice> choices;

    bool operator==(const Step&) const = default;
};

[[nodiscard]] std::string to_string(const Event& event);
[[nodiscard]] std::string to_string(const Step& step);

/// A path from the start of a run, as a file.
struct Path {
    std::string run;
    std::vector<Step> steps;
    std::string outcome;  ///< What the last step showed.
};
void write(std::ostream& out, const Path& path);
/// Returns what is wrong with a file.
[[nodiscard]] std::expected<Path, std::string> read_path(std::istream& in);

}  // namespace nic::explore
