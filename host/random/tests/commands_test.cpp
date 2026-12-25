#include "host/random/commands.hpp"

#include <gtest/gtest.h>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <string>

#include "host/checks/limits.hpp"
#include "host/checks/spec.hpp"
#include "host/random/operation.hpp"
#include "host/random/random.hpp"
#include "host/random/tests/printing.hpp"
#include "host/reference/command.hpp"
#include "host/reference/settings.hpp"
#include "interface/testbench.hpp"

namespace nic::random {
namespace {

/// VERSION_1, CTRL_VQ and MQ, without which there is no command.
constexpr std::uint64_t kFewestFeatures = 0x1'0042'0000;

std::set<reference::Fault> faults_of(const CommandChoice& choice) {
    return choice.fault ? std::set{*choice.fault} : std::set<reference::Fault>{};
}

class Commands : public testing::TestWithParam<Profile> {
  protected:
    [[nodiscard]] static reference::Limits limits() {
        const auto numbers = checks::spec::numbers(GetParam());
        return {.pairs = numbers.pairs, .unicast = numbers.unicast, .multicast = numbers.multicast};
    }
    [[nodiscard]] static reference::Settings settings() {
        return reference::reset_settings(limits(), reference::kFactoryAddress);
    }
};
INSTANTIATE_TEST_SUITE_P(Both, Commands, testing::Values(Profile::primary, Profile::small),
                         testing::PrintToStringParamName());

/// The commands are built without the reference model. If this fails, one of the two has
/// misread the specification, and it need not be the random host.
TEST_P(Commands, HaveExactlyTheFaultThatWasChosen) {
    Random random{3};
    // Every set of the five features that commands depend on.
    constexpr std::array<std::uint32_t, 5> kOptional = {18, 19, 23, 53, 60};
    for (std::uint32_t set = 0; set < 32; ++set) {
        std::uint64_t features = kFewestFeatures;
        for (std::uint32_t i = 0; i < kOptional.size(); ++i) {
            features |= std::uint64_t{(set >> i) & 1U} << kOptional.at(i);
        }
        ASSERT_TRUE(checks::may_negotiate(features));
        for (const CommandChoice& choice : command_choices(features)) {
            const std::uint32_t limit_draws = choice.fault ? 3 * limit_count(choice) : 0;
            for (std::uint32_t draw = 0; draw < 20 + limit_draws; ++draw) {
                CommandChoice drawn = choice;
                if (draw < limit_draws) {
                    drawn.limit = draw % limit_count(choice);
                }
                const auto bytes = command_bytes(random, drawn, settings(), limits());
                const auto verdict = reference::judge(bytes, features, limits());
                ASSERT_EQ(verdict.kind, choice.kind);
                ASSERT_EQ(verdict.faults, faults_of(choice));
            }
        }
    }
}

/// The fields of an RSS_CONFIG that has the length its own fields ask for.
std::set<std::string> broken_rules(const ByteString& bytes, std::uint32_t pairs) {
    const auto word = [&](std::size_t at) {
        return bytes.at(at) + (std::uint32_t{bytes.at(at + 1)} << 8U);
    };
    std::set<std::string> broken;
    const auto check = [&](bool holds, const std::string& rule) {
        if (!holds) {
            broken.insert(rule);
        }
    };
    const std::uint32_t entries = word(6) + 1;
    check(word(2) < 0x40 && word(4) == 0, "hash types");
    check(entries <= 128 && std::has_single_bit(entries), "table size");
    check(word(8) < pairs, "unclassified queue");
    std::size_t at = 10;
    for (std::uint32_t i = 0; i < entries; ++i, at += 2) {
        check(word(at) != pairs, "entry equal to P");
        check(word(at) <= pairs, "entry above P");
    }
    check(word(at) >= 1 && word(at) <= pairs, "largest TX queue");
    const std::size_t key = bytes.at(at + 2);
    check(key >= 40, "short key");
    check(key <= 40, "long key");
    EXPECT_EQ(bytes.size(), at + 3 + key);
    return broken;
}

TEST_P(Commands, BreakEachRuleOfRssConfigAlone) {
    Random random{11};
    const CommandChoice choice{.kind = reference::Kind::rss_config,
                               .fault = reference::Fault::wrong_value};
    std::map<std::string, int> alone;
    for (int i = 0; i < 1'000; ++i) {
        const auto broken =
            broken_rules(command_bytes(random, choice, settings(), limits()), limits().pairs);
        ASSERT_EQ(broken.size(), 1);
        ++alone[*broken.begin()];
    }
    EXPECT_EQ(alone.size(), 8);
    for (const auto& [rule, count] : alone) {
        EXPECT_GE(count, 20) << rule;
    }
}

TEST(WildCommand, IsLegalToSend) {
    Random random{6};
    for (int i = 0; i < 1'000; ++i) {
        ASSERT_GE(wild_command(random).size(), checks::kCommandBytes.smallest);
    }
}

}  // namespace
}  // namespace nic::random
