#include "tests/rv32/recordings.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "interface/observation.hpp"
#include "interface/testbench.hpp"
#include "tests/rehearsal/engine.hpp"
#include "tests/rehearsal/machine.hpp"

// The recordings of a card without and with rings break no rule on the card of
// tests/rehearsal. The random host brings its rings with part 2, so its episodes are left out.
namespace rv32 {

namespace {

std::vector<Recording> without_random_host(std::uint32_t part) {
    std::vector<Recording> list = recordings(part);
    std::erase_if(list, [](const Recording& each) { return each.name.starts_with("random-"); });
    return list;
}

std::string test_name(const testing::TestParamInfo<Recording>& info) {
    std::string name = info.param.name;
    std::ranges::replace(name, '-', '_');
    return name;
}

/// Runs it on a rehearsal card of this part.
std::string run(const Recording& recording, std::uint32_t part, std::string_view defect = {}) {
    return recording.run([&](nic::Profile profile, const nic::PowerOn& options,
                             nic::Observer& observer, nic::Scheduler& scheduler) {
        return rehearsal::make_machine(profile, options, observer, scheduler,
                                       {.defect = defect, .seed = 0, .part = part});
    });
}

class Recordings : public testing::TestWithParam<Recording> {};
TEST_P(Recordings, BreakNoRule) { EXPECT_EQ(run(GetParam(), 0), ""); }
INSTANTIATE_TEST_SUITE_P(WithoutRings, Recordings, testing::ValuesIn(without_random_host(0)),
                         test_name);

class RecordingsWithRings : public testing::TestWithParam<Recording> {};
TEST_P(RecordingsWithRings, BreakNoRule) { EXPECT_EQ(run(GetParam(), 1), ""); }
INSTANTIATE_TEST_SUITE_P(Part1, RecordingsWithRings, testing::ValuesIn(without_random_host(1)),
                         test_name);

class RecordingsWithStops : public testing::TestWithParam<Recording> {};
TEST_P(RecordingsWithStops, BreakNoRule) { EXPECT_EQ(run(GetParam(), 2), ""); }
INSTANTIATE_TEST_SUITE_P(Part2, RecordingsWithStops, testing::ValuesIn(without_random_host(2)),
                         test_name);

TEST(RecordingWithRings, NeedsEveryStartInOnePass) {
    const std::vector<Recording> list = recordings(1);
    const auto longest = std::ranges::find(list, "longest-passes", &Recording::name);
    ASSERT_NE(longest, list.end());
    EXPECT_EQ(run(*longest, 1, "no START"), "no QUEUE pass has started every queue");
}

TEST(RecordingWithStops, NeedsEveryForceAndReleaseInOnePass) {
    const std::vector<Recording> list = recordings(2);
    const auto stuck = std::ranges::find(list, "stuck-queues", &Recording::name);
    ASSERT_NE(stuck, list.end());
    EXPECT_EQ(run(*stuck, 2, "one call with FORCE"),
              "no pass of event 2 has forced and released every queue");
}

}  // namespace
}  // namespace rv32
