#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <set>
#include <string>
#include <string_view>

#include "host/checks/coverage.hpp"
#include "host/checks/spec.hpp"
#include "host/random/commands.hpp"
#include "host/random/operation.hpp"
#include "host/random/player.hpp"
#include "host/random/random.hpp"
#include "host/random/tests/flaws.hpp"
#include "host/random/tests/printing.hpp"
#include "host/reference/command.hpp"
#include "host/reference/settings.hpp"
#include "interface/testbench.hpp"

namespace nic::random {
namespace {

using Names = std::set<std::string>;

constexpr std::uint64_t kAllFeatures =
    (std::uint64_t{checks::spec::kFeaturesHigh} << 32U) | checks::spec::kFeaturesLow;
/// VERSION_1, CTRL_VQ and MQ, without which there is no command.
constexpr std::uint64_t kFewestFeatures = 0x1'0042'0000;

/// The bins that one command alone counts in.
Names bins_of(Profile profile, std::uint64_t features, const ByteString& command,
              std::string_view prefix) {
    const Episode episode{
        .beginning = {.features = features},
        .operations = {{.id = 0, .action = SendCommand{command}, .place = {}, .run_ns = 0}}};
    const Played played = play({.profile = profile, .make = with(Flaw::none)}, episode);
    EXPECT_EQ(played.state, State::pass) << played.reason;
    Names names;
    for (const auto& [name, count] : played.coverage.bins()) {
        if (count != 0 && name.starts_with(prefix)) {
            names.insert(name);
        }
    }
    return names;
}

/// All bins with this prefix.
Names bins(std::string_view prefix) {
    Names names;
    for (const auto& [name, count] : checks::Coverage{}.bins()) {
        if (name.starts_with(prefix)) {
            names.insert(name);
        }
    }
    return names;
}

class Bins : public testing::TestWithParam<Profile> {
  protected:
    [[nodiscard]] static reference::Limits limits() {
        const auto numbers = checks::spec::numbers(GetParam());
        return {.pairs = numbers.pairs, .unicast = numbers.unicast, .multicast = numbers.multicast};
    }
    [[nodiscard]] static reference::Settings settings() {
        return reference::reset_settings(limits(), reference::kFactoryAddress);
    }
};
INSTANTIATE_TEST_SUITE_P(Both, Bins, testing::Values(Profile::primary, Profile::small),
                         testing::PrintToStringParamName());

TEST_P(Bins, ReachEachBinOfX01WithOneChoice) {
    Random random{4};
    Names reached;
    for (const std::uint64_t features : {kAllFeatures, kFewestFeatures}) {
        for (const CommandChoice& choice : command_choices(features)) {
            const Names names = bins_of(
                GetParam(), features, command_bytes(random, choice, settings(), limits()), "X-01");
            ASSERT_EQ(names.size(), 1);
            reached.insert(*names.begin());
        }
    }
    EXPECT_EQ(reached, bins("X-01"));
}

TEST_P(Bins, ReachEachBinOfX03WithOneSize) {
    Random random{5};
    Names reached;
    const auto add = [&](const ListSizes& sizes, std::string_view list) {
        const auto bytes =
            command_bytes(random, {.kind = reference::Kind::mac_table_set, .fault = {}}, settings(),
                          limits(), sizes);
        const std::string prefix = "X-03 " + std::string{list};
        const Names names = bins_of(GetParam(), kAllFeatures, bytes, prefix);
        // With a capacity of 2, a list of one entry is also one below the capacity.
        EXPECT_EQ(
            names.size(),
            GetParam() == Profile::small && std::max(sizes.unicast, sizes.multicast) == 1 ? 2 : 1);
        reached.insert(names.begin(), names.end());
    };
    const auto sizes = [](std::uint32_t capacity) {
        return std::set<std::uint32_t>{0, 1, capacity - 1, capacity, capacity + 1};
    };
    for (const std::uint32_t size : sizes(limits().unicast)) {
        add({.unicast = size, .multicast = 0}, "unicast");
    }
    for (const std::uint32_t size : sizes(limits().multicast)) {
        add({.unicast = 0, .multicast = size}, "multicast");
    }
    EXPECT_EQ(reached, bins("X-03"));
}

}  // namespace
}  // namespace nic::random
