#include "host/random/workers.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <csignal>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace nic::random {
namespace {

using std::chrono::milliseconds;

TEST(Workers, BringTheOutputInTheOrderOfTheWorks) {
    // More than a pipe holds, so the reading must go on while the work runs.
    const std::string big(300'000, 'x');
    std::vector<Work> works;
    works.emplace_back([&](const auto& send) { send(big); });
    for (const char* text : {"a", "b", "c"}) {
        works.emplace_back([text](const auto& send) {
            send(text);
            send("!");
        });
    }
    const auto results = run_workers(works, 2, milliseconds{60'000});
    ASSERT_EQ(results.size(), works.size());
    EXPECT_EQ(results.at(0).output, big);
    EXPECT_EQ(results.at(1).output, "a!");
    EXPECT_EQ(results.at(3).output, "c!");
    for (const WorkResult& result : results) {
        EXPECT_EQ(result.end, End::done);
        EXPECT_EQ(result.reason, "");
    }
}

TEST(Workers, NameTheReasonAndKeepWhatWasSent) {
    const std::vector<Work> works = {
        [](const auto& send) {
            send("before");
            (void)std::raise(SIGKILL);
        },
        [](const auto& /*send*/) { std::_Exit(7); },
        [](const auto& /*send*/) { throw std::runtime_error{"expected in this test"}; },
        [](const auto& send) { send("fine"); },
    };
    const auto results = run_workers(works, 4, milliseconds{60'000});
    EXPECT_EQ(results.at(0).output, "before");
    EXPECT_EQ(results.at(0).end, End::crash);
    EXPECT_EQ(results.at(0).reason, "crash: ended by signal 9");
    EXPECT_EQ(results.at(1).end, End::crash);
    EXPECT_EQ(results.at(1).reason, "crash: exit code 7");
    EXPECT_EQ(results.at(2).end, End::exception);
    EXPECT_EQ(results.at(3).end, End::done);
}

TEST(Workers, StartAnotherProgram) {
    const std::vector<Work> works = {program({"/bin/sh", "-c", "echo hello; exit 7"}),
                                     program({"/no/such/program"})};
    const auto results = run_workers(works, 2, milliseconds{60'000});
    EXPECT_EQ(results.at(0).output, "hello\n");
    EXPECT_EQ(results.at(0).reason, "crash: exit code 7");
    EXPECT_EQ(results.at(1).end, End::exception);
}

TEST(Workers, StopAtTheTimeLimit) {
    const std::vector<Work> works = {[](const auto& send) {
        send("begun");
        while (true) {
            std::this_thread::sleep_for(std::chrono::seconds{1});
        }
    }};
    const auto results = run_workers(works, 1, milliseconds{50});
    EXPECT_EQ(results.front().end, End::time_limit);
    EXPECT_EQ(results.front().reason, "stopped after the time limit of 50 ms");
}

}  // namespace
}  // namespace nic::random
