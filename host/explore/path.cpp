#include "host/explore/path.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <istream>
#include <ostream>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

namespace nic::explore {
namespace {

constexpr std::string_view kTitle = "explore path 1";
constexpr std::array<std::string_view, 8> kNames = {"frame",  "finish", "coalescing", "deadline",
                                                    "change", "lose",   "send",       "age"};
constexpr std::uint32_t kMostBytes = 0xFF;
constexpr std::uint32_t kMostAccesses = 0xFFFF;

}  // namespace

std::string to_string(const Event& event) {
    return std::string{kNames.at(std::to_underlying(event.kind))} + " " +
           std::to_string(event.queue) + " " + std::to_string(event.place) + " " +
           std::to_string(event.what);
}

std::string to_string(const Step& step) {
    if (!step.pass) {
        return "event " + (step.choices.empty() ? "" : to_string(step.choices.front().event));
    }
    std::string text = "pass";
    for (const Choice& choice : step.choices) {
        text += " | " + std::to_string(choice.access) + " " + to_string(choice.event);
    }
    return text;
}

void write(std::ostream& out, const Path& path) {
    out << kTitle << "\nrun " << path.run << "\n";
    for (const Step& step : path.steps) {
        out << to_string(step) << "\n";
    }
    out << "outcome " << path.outcome << "\n";
}

namespace {

std::expected<Event, std::string> read_event(std::istream& in) {
    std::string name;
    std::array<std::uint32_t, 3> numbers{};
    in >> name;
    for (std::uint32_t& number : numbers) {
        in >> number;
    }
    const auto* const kind = std::ranges::find(kNames, name);
    if (!in || kind == kNames.end() ||
        std::ranges::any_of(numbers, [](std::uint32_t number) { return number > kMostBytes; })) {
        return std::unexpected("not an event");
    }
    return Event{.kind = static_cast<Event::Kind>(kind - kNames.begin()),
                 .queue = static_cast<std::uint8_t>(numbers[0]),
                 .place = static_cast<std::uint8_t>(numbers[1]),
                 .what = static_cast<std::uint8_t>(numbers[2])};
}

std::expected<Step, std::string> read_step(const std::string& line) {
    std::istringstream in{line};
    std::string word;
    in >> word;
    Step step{.pass = word == "pass", .choices = {}};
    if (word != "pass" && word != "event") {
        return std::unexpected("neither a pass nor an event");
    }
    while (step.pass ? static_cast<bool>(in >> word) : step.choices.empty()) {
        std::uint32_t access = 0;
        if (step.pass && (word != "|" || !(in >> access) || access > kMostAccesses)) {
            return std::unexpected("no number of an access");
        }
        const auto event = read_event(in);
        if (!event) {
            return std::unexpected(event.error());
        }
        step.choices.push_back({.access = static_cast<std::uint16_t>(access), .event = *event});
    }
    if (!std::ranges::is_sorted(step.choices, {}, &Choice::access)) {
        return std::unexpected("the accesses are not in their order");
    }
    return step;
}

}  // namespace

std::expected<Path, std::string> read_path(std::istream& in) {
    Path path;
    std::string line;
    if (!std::getline(in, line) || line != kTitle) {
        return std::unexpected("line 1: not a path of the explorer in version 1");
    }
    for (std::size_t number = 2; std::getline(in, line); ++number) {
        const auto wrong = [&](const std::string& what) {
            return std::unexpected("line " + std::to_string(number) + ": " + what);
        };
        const std::size_t space = line.find(' ');
        const std::string_view first = std::string_view{line}.substr(0, space);
        const std::string rest = space == std::string::npos ? "" : line.substr(space + 1);
        if (number == 2) {
            if (first != "run") {
                return wrong("no name of a run");
            }
            path.run = rest;
        } else if (first == "outcome") {
            path.outcome = rest;
            return path;
        } else if (auto step = read_step(line)) {
            path.steps.push_back(std::move(*step));
        } else {
            return wrong(step.error());
        }
    }
    return std::unexpected("the file has no outcome, so it is not complete");
}

}  // namespace nic::explore
