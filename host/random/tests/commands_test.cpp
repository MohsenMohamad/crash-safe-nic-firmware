#include "host/random/commands.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <set>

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
            for (int draw = 0; draw < 20; ++draw) {
                const auto bytes = command_bytes(random, choice, settings(), limits());
                const auto verdict = reference::judge(bytes, features, limits());
                ASSERT_EQ(verdict.kind, choice.kind);
                ASSERT_EQ(verdict.faults, faults_of(choice));
            }
        }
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
