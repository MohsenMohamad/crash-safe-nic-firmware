#include "tests/directed/bench.hpp"

#include <gtest/gtest-spi.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "generator.hpp"
#include "host/checks/spec.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/settings.h"
#include "interface/testbench.hpp"
#include "script.hpp"

// How the bench of the rows ends, whether or not the test gets to its last line.
namespace {

using nic::Observed;
using script::Generator;
using script::Script;

/// What the next machine or device replays, and how often it was closed.
struct Replay {
    std::vector<nic::Observation> entries;
    int closed = 0;
};

Replay& replay() {
    static Replay next;
    return next;
}

/// What the card shows at every offset.
constexpr std::uint32_t kWord = 7;

/// Hands out a finished record. A stimulus does nothing.
template <typename Base>
class Player : public Base {
  public:
    Player(nic::Observer& observer, nic::Scheduler* scheduler)
        : observer_{&observer}, scheduler_{scheduler} {
        for (const nic::Observation& entry : replay().entries) {
            observer_->observe(entry);
            if (scheduler_ != nullptr &&
                (entry.kind == Observed::read || entry.kind == Observed::write)) {
                scheduler_->after({.address = entry.address,
                                   .value = entry.value,
                                   .write = entry.kind == Observed::write},
                                  *this);
            }
        }
    }

    [[nodiscard]] std::uint64_t now_ns() const override { return replay().entries.back().time_ns; }
    void set_link(bool /*up*/, std::uint32_t /*rate_kbit*/) override {}
    void set_host_enable(std::uint32_t /*queue*/, bool /*enabled*/) override {}
    void set_driver_ok(std::uint64_t /*negotiated_features*/) override {}
    void request_reset() override {}
    void post_command(std::span<const std::uint8_t> /*bytes*/) override {}
    void post_request(std::span<const std::uint8_t> /*bytes*/) override {}
    void hold_old_generation(bool /*on*/) override {}
    void set_misuse(std::uint32_t /*bits*/) override {}
    void raise_event(std::uint32_t /*event*/) override {}
    void raise_queue(std::uint32_t /*queue*/) override {}
    void lose_next(std::uint32_t /*event*/) override {}
    void restart_cpu(std::uint32_t /*cause*/) override {}
    std::uint64_t receive(std::span<const std::uint8_t> /*bytes*/, std::uint64_t /*arrival_ns*/,
                          std::uint64_t /*classify_ns*/) override {
        return 0;
    }
    [[nodiscard]] std::uint32_t active_word(std::uint32_t /*offset*/) const override {
        return kWord;
    }

    void run_until(std::uint64_t /*time_ns*/) override {}
    void close() override {
        ++replay().closed;
        observer_->observe({.number = replay().entries.size(),
                            .time_ns = now_ns(),
                            .address = 0,
                            .value = 0,
                            .kind = Observed::closed});
    }

  private:
    nic::Observer* observer_;
    nic::Scheduler* scheduler_;
};

class PlayedMachine final : public Player<nic::Machine> {
  public:
    using Player::Player;
    void run_pass() override {}
};

class PlayedDevice final : public Player<nic::Device> {
  public:
    using Player::Player;
    [[nodiscard]] std::uint32_t read(std::uint32_t /*address*/) override { return 0; }
    void write(std::uint32_t /*address*/, std::uint32_t /*value*/) override {}
};

/// The failures that `test` leads to.
std::vector<std::string> failures_of(const std::function<void()>& test) {
    testing::TestPartResultArray results;
    {
        const testing::ScopedFakeTestPartResultReporter reporter{
            testing::ScopedFakeTestPartResultReporter::INTERCEPT_ONLY_CURRENT_THREAD, &results};
        test();
    }
    std::vector<std::string> messages;
    messages.reserve(static_cast<std::size_t>(results.size()));
    for (int i = 0; i < results.size(); ++i) {
        messages.emplace_back(results.GetTestPartResult(i).message());
    }
    return messages;
}

/// Replays this record, with a level that cannot exist at its end or without it.
void prepare(Script record, bool wrong) {
    if (wrong) {
        record.level(REG_LINK_STATE, 2);
        record.pending(EVENT_LINK);
    }
    replay() = {.entries = std::move(record.entries()), .closed = 0};
}

Script of_firmware() {
    Generator g;
    g.clear_start();
    return g.record();
}

Script of_device() {
    Script s;
    s.start(0);
    return s;
}

void expect_one_report(const std::vector<std::string>& failures) {
    ASSERT_EQ(failures.size(), 1U);
    EXPECT_TRUE(failures[0].contains("CHK-REG")) << failures[0];
    EXPECT_TRUE(failures[0].contains("possible values")) << failures[0];
    EXPECT_EQ(replay().closed, 1);
}

TEST(Bench, ReportsWhatTheChecksFoundIfTheTestStopsEarly) {
    prepare(of_firmware(), true);
    expect_one_report(failures_of([] { const directed::Bench bench; }));
    prepare(of_device(), true);
    expect_one_report(failures_of([] { const directed::DeviceBench bench{0}; }));
}

TEST(Bench, ReportsOnceIfTheTestFinishes) {
    prepare(of_firmware(), true);
    expect_one_report(failures_of([] {
        directed::Bench bench;
        bench.finish();
    }));
    prepare(of_device(), true);
    expect_one_report(failures_of([] {
        directed::DeviceBench bench{0};
        bench.finish({});
    }));
}

/// The checks that had nothing to judge are not reported either, because the reason
/// is that the test stopped.
TEST(Bench, AddsNothingToACleanRecord) {
    prepare(of_device(), false);
    EXPECT_EQ(failures_of([] { const directed::DeviceBench bench{0}; }).size(), 0U);
    EXPECT_EQ(replay().closed, 1);
    prepare(of_firmware(), false);
    EXPECT_EQ(failures_of([] { const directed::Bench bench; }).size(), 0U);
    EXPECT_EQ(replay().closed, 1);
}

/// A refused frame fails the run and gets no number, so the next one is frame 0.
TEST(Bench, RefusesAFrameFromThePast) {
    prepare(of_firmware(), false);
    const auto failures = failures_of([] {
        directed::Bench bench;
        const auto& frames = bench.suite().timeline().host.frames();
        const std::uint64_t now_ns = bench.machine().now_ns();
        bench.machine().receive({}, now_ns - 1, 0);
        EXPECT_TRUE(frames.empty());
        bench.machine().receive({}, now_ns, 0);
        EXPECT_TRUE(frames.contains(0));
    });
    ASSERT_EQ(failures.size(), 1U);
    EXPECT_TRUE(failures[0].contains("CHK-HARNESS")) << failures[0];
    EXPECT_TRUE(failures[0].contains("receive")) << failures[0];
}

/// A wrong offset fails the run and does not reach the card.
TEST(Bench, AsksOnlyForWordsThatTheProfileLists) {
    constexpr std::uint32_t kEnd = SET_COALESCING + (8 * SET_COALESCING_STRIDE);
    for (const bool listed : {true, false}) {
        prepare(of_firmware(), false);
        std::uint32_t word = 0;
        const auto failures = failures_of([&] {
            const directed::Bench bench;
            word = bench.machine().active_word(listed ? kEnd - 4 : kEnd);
        });
        EXPECT_EQ(word, listed ? kWord : 0);
        ASSERT_EQ(failures.size(), listed ? 0U : 1U);
        if (!listed) {
            EXPECT_TRUE(failures[0].contains("CHK-HARNESS")) << failures[0];
            EXPECT_TRUE(failures[0].contains("active_word")) << failures[0];
        }
    }
}

}  // namespace

std::uint32_t directed::built_stage() { return 1; }
std::uint32_t directed::built_part() { return 0; }
std::uint32_t directed::built_card_part() { return 0; }

namespace nic {

std::unique_ptr<Machine> make_machine(Profile /*profile*/, const PowerOn& /*options*/,
                                      Observer& observer, Scheduler& scheduler) {
    return std::make_unique<PlayedMachine>(observer, &scheduler);
}

std::unique_ptr<Device> make_device(Profile /*profile*/, const PowerOn& /*options*/,
                                    Observer& observer) {
    return std::make_unique<PlayedDevice>(observer, nullptr);
}

}  // namespace nic
