#include "host/random/frames.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <optional>
#include <ostream>
#include <string>

#include "host/checks/limits.hpp"
#include "host/random/operation.hpp"
#include "host/random/random.hpp"
#include "host/reference/classifier.hpp"
#include "host/reference/settings.hpp"

namespace nic::random {
namespace {

/// Settings in which each aim can be reached.
reference::Settings some_settings(const reference::Limits& limits) {
    reference::Settings settings = reference::reset_settings(limits, reference::kFactoryAddress);
    settings.vlans = {5, 4'095};
    return settings;
}

struct AimCase {
    Aim aim = Aim::accept;
    std::optional<reference::Drop> drop;
    std::string name;
};
void PrintTo(const AimCase& value, std::ostream* out) { *out << value.name; }

class Frames : public testing::TestWithParam<AimCase> {};
INSTANTIATE_TEST_SUITE_P(
    Each, Frames,
    testing::Values(AimCase{.aim = Aim::length, .drop = reference::Drop::length, .name = "length"},
                    AimCase{.aim = Aim::mode, .drop = reference::Drop::mode, .name = "mode"},
                    AimCase{.aim = Aim::vlan, .drop = reference::Drop::vlan, .name = "vlan"},
                    AimCase{.aim = Aim::accept, .drop = {}, .name = "accept"}),
    testing::PrintToStringParamName());

TEST_P(Frames, MeetTheirAim) {
    const reference::Limits limits{.pairs = 2, .unicast = 2, .multicast = 2};
    const reference::Settings settings = some_settings(limits);
    Random random{7};
    std::uint32_t met = 0;
    for (int i = 0; i < 1'000; ++i) {
        const ByteString bytes = frame_bytes(random, GetParam().aim, settings);
        ASSERT_LE(bytes.size(), checks::kLargestFrame);
        const auto outcome = reference::classify(bytes, {}, settings);
        met += outcome.drop == GetParam().drop ? 1 : 0;
    }
    // Lengths and packets have odd values now and then, so a few frames miss.
    EXPECT_GE(met, 850);
}

}  // namespace
}  // namespace nic::random
