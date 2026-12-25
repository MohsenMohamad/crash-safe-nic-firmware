#include "host/random/fuzz.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <print>
#include <span>
#include <vector>

#include "host/checks/judged.hpp"
#include "host/random/commands.hpp"
#include "host/random/identity.hpp"
#include "host/random/operation.hpp"
#include "host/random/player.hpp"
#include "host/random/random.hpp"
#include "host/random/replay.hpp"
#include "host/reference/settings.hpp"
#include "interface/testbench.hpp"

namespace nic::random {
namespace {

constexpr std::size_t kMostCommands = 64;
/// More noise would only use up the input.
constexpr std::uint8_t kMostNoise = 32;

/// Takes the input from front to back. Behind its end there are zeros.
class Input {
  public:
    explicit Input(std::span<const std::uint8_t> data) : data_{data} {}

    [[nodiscard]] bool empty() const { return data_.empty(); }
    std::uint8_t byte() {
        if (data_.empty()) {
            return 0;
        }
        const std::uint8_t value = data_.front();
        data_ = data_.subspan(1);
        return value;
    }
    ByteString bytes(std::size_t size) {
        const auto part = data_.first(std::min(size, data_.size()));
        data_ = data_.subspan(part.size());
        return {part.begin(), part.end()};
    }

  private:
    std::span<const std::uint8_t> data_;
};

/// VERSION_1, CTRL_VQ and MQ, and one bit of the input for each feature that a command needs.
std::uint64_t features(std::uint8_t choice) {
    constexpr std::array<std::uint32_t, 5> kOptional = {18, 19, 23, 53, 60};
    std::uint64_t set =
        (std::uint64_t{1} << 32U) | (std::uint64_t{1} << 17U) | (std::uint64_t{1} << 22U);
    for (std::size_t i = 0; i < kOptional.size(); ++i) {
        set |= ((choice >> i) & 1U) != 0 ? 0 : std::uint64_t{1} << kOptional.at(i);
    }
    return set;
}

/// Bytes as they are, or a command of the generator with up to three bytes changed. The
/// fuzzer alone would hardly ever find a right length.
ByteString command(Input& input, std::uint8_t control, std::uint64_t negotiated,
                   const reference::Limits& limits) {
    if ((control & 3U) == 0) {
        ByteString bytes = input.bytes(input.byte() % kMostNoise);
        bytes.resize(std::max<std::size_t>(bytes.size(), 2));
        return bytes;
    }
    std::vector<CommandChoice> choices = command_choices(negotiated);
    if ((control & 8U) != 0) {
        std::erase_if(choices,
                      [](const CommandChoice& choice) { return choice.fault.has_value(); });
    }
    const CommandChoice choice = choices.at(input.byte() % choices.size());
    Random random{input.byte()};
    ByteString bytes = command_bytes(
        random, choice, reference::reset_settings(limits, reference::kFactoryAddress), limits);
    const std::uint32_t changes = (control & 32U) != 0 ? control >> 6U : 0;
    for (std::uint32_t change = 0; change < changes; ++change) {
        const std::size_t low = input.byte();
        const std::size_t place = low | (std::size_t{input.byte()} << 8U);
        bytes.at(place % bytes.size()) = input.byte();
    }
    return bytes;
}

}  // namespace

FuzzCase fuzz_case(std::span<const std::uint8_t> data) {
    Input input{data};
    const std::uint8_t first = input.byte();
    FuzzCase result{
        .profile = (first & 1U) != 0 ? Profile::small : Profile::primary,
        .episode = {.beginning = {.features = features(first >> 1U)}, .operations = {}}};
    const auto numbers = checks::spec::numbers(result.profile);
    const reference::Limits limits{
        .pairs = numbers.pairs, .unicast = numbers.unicast, .multicast = numbers.multicast};
    std::uint64_t id = 0;
    while (!input.empty() && id < kMostCommands) {
        const std::uint8_t control = input.byte();
        Operation operation{.id = id++, .action = Wait{}, .place = {}, .run_ns = 0};
        operation.action = SendCommand{
            .bytes = command(input, control, result.episode.beginning.features, limits)};
        if ((control & 4U) != 0) {
            operation.run_ns = std::uint64_t{input.byte()} * 1'000;
        }
        result.episode.operations.push_back(std::move(operation));
    }
    return result;
}

void fuzz(const checks::JudgedMachine::Make& make, std::span<const std::uint8_t> data) {
    const FuzzCase input = fuzz_case(data);
    if (input.episode.operations.empty()) {
        return;
    }
    const Played played = play({.profile = input.profile, .make = make}, input.episode);
    if (played.state == State::pass) {
        return;
    }
    const bool failed = played.state == State::fail;
    Replay replay{
        .identity = this_program(),
        .profile = input.profile,
        .seed = 0,
        .episodes = {{.episode = input.episode, .steps = played.steps, .hash = played.hash}},
        .ending = failed ? Ending::fail : Ending::error,
        .failure = played.failure};
    replay.episodes.front().episode.operations.resize(played.steps);
    std::println(stderr, "{}", played.reason);
    std::print("{}", to_text(replay));
    (void)std::fflush(nullptr);
    std::abort();
}

}  // namespace nic::random
