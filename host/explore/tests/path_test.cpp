#include "host/explore/path.hpp"

#include <gtest/gtest.h>

#include <sstream>
#include <string>
#include <string_view>

namespace nic::explore {
namespace {

using Kind = Event::Kind;

Path example() {
    return {.run = "E2",
            .steps = {{.pass = true, .choices = {}},
                      {.pass = false,
                       .choices = {{.access = 0, .event = {.kind = Kind::send, .queue = 1}}}},
                      {.pass = true,
                       .choices = {{.access = 3, .event = {.kind = Kind::finish, .queue = 1}},
                                   {.access = 7,
                                    .event = {.kind = Kind::change,
                                              .queue = Event::kWholeCard,
                                              .what = 1}}}}},
            .outcome = "INV-1 | entry 7"};
}

TEST(Path, KeepsEverythingInItsFile) {
    std::stringstream file;
    write(file, example());
    EXPECT_EQ(file.str(),
              "explore path 1\n"
              "run E2\n"
              "pass\n"
              "event send 1 0 0\n"
              "pass | 3 finish 1 0 0 | 7 change 255 0 1\n"
              "outcome INV-1 | entry 7\n");
    const auto path = read_path(file);
    ASSERT_TRUE(path) << path.error();
    EXPECT_EQ(path->run, example().run);
    EXPECT_EQ(path->steps, example().steps);
    EXPECT_EQ(path->outcome, example().outcome);
}

struct WrongFile {
    std::string_view name;
    std::string_view text;  ///< Behind the title and the run.
    std::string_view error;
};
class AWrongFile : public testing::TestWithParam<WrongFile> {};

TEST_P(AWrongFile, IsRefusedWithItsLine) {
    std::istringstream file{"explore path 1\nrun E1\n" + std::string{GetParam().text}};
    const auto path = read_path(file);
    ASSERT_FALSE(path);
    EXPECT_EQ(path.error(), GetParam().error);
}

INSTANTIATE_TEST_SUITE_P(
    Each, AWrongFile,
    testing::Values(
        WrongFile{"cut", "pass\n", "the file has no outcome, so it is not complete"},
        WrongFile{"word", "step\noutcome x\n", "line 3: neither a pass nor an event"},
        WrongFile{"event", "pass\nevent melt 0 0 0\noutcome x\n", "line 4: not an event"},
        WrongFile{"number", "event frame 0 0 256\noutcome x\n", "line 3: not an event"},
        WrongFile{"access", "pass | x frame 0 0 0\noutcome x\n", "line 3: no number of an access"},
        WrongFile{"order", "pass | 4 frame 0 0 0 | 3 frame 0 0 0\noutcome x\n",
                  "line 3: the accesses are not in their order"}),
    [](const auto& test) { return std::string{test.param.name}; });

TEST(Path, NeedsItsTitleAndItsRun) {
    std::istringstream other{"replay 3\n"};
    EXPECT_FALSE(read_path(other));
    std::istringstream without{"explore path 1\npass\noutcome x\n"};
    EXPECT_FALSE(read_path(without));
}

}  // namespace
}  // namespace nic::explore
