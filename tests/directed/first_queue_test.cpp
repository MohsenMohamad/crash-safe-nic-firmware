#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "bench.hpp"
#include "driver.hpp"
#include "host/checks/check.hpp"
#include "host/checks/journal.hpp"
#include "host/checks/spec.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"
#include "ring_driver.hpp"
#include "ring_row.hpp"
#include "rings.hpp"
#include "stimuli.hpp"
#include "traffic.hpp"

// The start of a queue, the order of its accesses, the guest clock, and events that get
// lost: W-QUE-01, W-RAC-20, W-VHU-14, W-VHU-15, W-CPU-21, W-LOP-19.
namespace directed {
namespace {

namespace spec = nic::checks::spec;
using nic::Observed;
using nic::checks::PassRecord;

/// Start S3 without the enable of queue 1, which has these chains.
RingDriver::Setup queue_1_off(std::uint8_t chains) {
    RingDriver::Setup setup;
    setup.without_enable = 1U << 1U;
    setup.prepare = [chains](GuestMemory& memory) {
        for (std::uint8_t i = 0; i < chains; ++i) {
            memory.offer_transmit(1, i, numbered_frame(60, i));
        }
    };
    return setup;
}

class W_QUE_01 : public RingRow {
  protected:
    void expect_start(nic::Profile profile, std::uint8_t chains, std::uint32_t floor) {
        RingDriver::Setup setup = queue_1_off(chains);
        setup.profile = profile;
        RingDriver driver{setup};
        EXPECT_FALSE(driver.start_ns(1)) << "START of a queue that is off";
        driver.card().set_host_enable(1, true);
        driver.run_for(kMillisecond);
        trigger(driver.queue_value(1, REG_Q_HOST) == 1, "the host enables queue 1");
        const auto& passes = driver.bench().start().passes;
        const auto pass = std::ranges::find_if(passes, [](const PassRecord& each) {
            return !each.written(spec::queue_reg(1, REG_Q_CMD)).empty();
        });
        ASSERT_NE(pass, passes.end());
        EXPECT_EQ(pass->event, EVENT_QUEUE);
        EXPECT_EQ(pass->written(spec::queue_reg(1, REG_Q_RATE)), Values{floor});
        EXPECT_EQ(pass->written(spec::queue_reg(1, REG_Q_BURST)), Values{3'036});
        EXPECT_EQ(pass->written(spec::queue_reg(1, REG_Q_CMD)), Values{1});
        const auto place = [&](std::uint32_t offset) {
            return std::ranges::find_if(pass->accesses, [&](const nic::checks::Access& access) {
                return access.write && access.address == spec::queue_reg(1, offset);
            });
        };
        EXPECT_LT(place(REG_Q_RATE), place(REG_Q_CMD));
        EXPECT_LT(place(REG_Q_BURST), place(REG_Q_CMD));
        EXPECT_EQ(driver.record_from_start(1).times(Observed::fetch, 1), Times(chains, 0));
        driver.finish(chains == 0 ? RingDriver::Chains::none : RingDriver::Chains::some);
    }
};

TEST_F(W_QUE_01, ThreeChainsWait) { expect_start(nic::Profile::primary, 3, 9'765); }
/// Two places, so the third chain waits for the first.
TEST_F(W_QUE_01, SmallProfile) { expect_start(nic::Profile::small, 2, 976); }
TEST_F(W_QUE_01, NeighborEmptyRing) { expect_start(nic::Profile::primary, 0, 9'765); }

class W_RAC_20 : public RingRow {
  protected:
    enum class Doorbell : std::uint8_t { before, after, none };
    /// The times of START and of the doorbell. `start_ns` is that of a run without one.
    void expect_one_fetch(Doorbell doorbell) {
        std::uint64_t expected_ns = 0;
        {
            RingDriver driver{queue_1_off(1)};
            driver.card().set_host_enable(1, true);
            driver.run_for(kMillisecond);
            expected_ns = driver.start_ns(1).value_or(0);
        }
        RingDriver driver{queue_1_off(1)};
        std::optional<std::uint64_t> rung_ns;
        const auto ring_now = [&](bool now) {
            if (now && !rung_ns) {
                rung_ns = driver.card().now_ns();
                driver.doorbell(1);
            }
        };
        driver.bench().on_after = [&](const nic::Access& /*access*/) {
            ring_now(doorbell == Doorbell::before && driver.card().now_ns() + 100 == expected_ns);
        };
        driver.bench().on_before = [&](const nic::Access& /*access*/) {
            ring_now(doorbell == Doorbell::after && driver.card().now_ns() == expected_ns + 100);
        };
        driver.card().set_host_enable(1, true);
        driver.run_for(kMillisecond);
        const std::uint64_t start_ns = driver.start_ns(1).value_or(0);
        trigger(start_ns != 0 && start_ns == expected_ns &&
                    rung_ns.has_value() == (doorbell != Doorbell::none),
                "START, and a doorbell 100 ns before or after it");
        EXPECT_EQ(driver.record_from_start(1).times(Observed::fetch, 1), Times{0});
        EXPECT_EQ(driver.memory().used(1), 1U);
        driver.finish();
    }
};

TEST_F(W_RAC_20, DoorbellBefore) { expect_one_fetch(Doorbell::before); }
TEST_F(W_RAC_20, DoorbellAfter) { expect_one_fetch(Doorbell::after); }
TEST_F(W_RAC_20, NeighborNoDoorbell) { expect_one_fetch(Doorbell::none); }

class W_VHU_14 : public RingRow {
  protected:
    /// The accesses of a queue to its ring, in the order of the record.
    static std::vector<Observed> accesses(RingDriver& driver, std::uint32_t queue) {
        std::vector<Observed> kinds;
        for (const nic::Observation& entry : driver.bench().entries()) {
            const bool of_ring =
                entry.kind == Observed::available_index || entry.kind == Observed::fetch ||
                entry.kind == Observed::used_element || entry.kind == Observed::used_index ||
                entry.kind == Observed::available_flags || entry.kind == Observed::notify;
            // A queue may look at its ring once more when a place gets free.
            const bool again = entry.kind == Observed::available_index && !kinds.empty();
            if (entry.address == queue && of_ring && !again) {
                kinds.push_back(entry.kind);
            }
        }
        return kinds;
    }
    void expect_order(bool notifies) {
        std::vector<Observed> expected = {Observed::available_index, Observed::fetch,
                                          Observed::used_element, Observed::used_index,
                                          Observed::available_flags};
        if (notifies) {
            expected.push_back(Observed::notify);
        }
        RingDriver driver;
        const std::uint16_t flags = notifies ? 0 : 1;
        driver.memory().set_flags(0, flags);
        driver.memory().set_flags(1, flags);
        driver.receive(numbered_frame(64, 0));
        driver.offer(1, numbered_frame(60, 0));
        ring(driver, 1, "one chain in each direction");
        driver.run_for(10 * kMicrosecond);
        EXPECT_EQ(accesses(driver, 0), expected);
        EXPECT_EQ(accesses(driver, 1), expected);
        driver.finish();
    }
};

TEST_F(W_VHU_14, OrderOfTheAccesses) { expect_order(true); }
TEST_F(W_VHU_14, NeighborNoNotification) { expect_order(false); }

class W_VHU_15 : public RingRow {
  protected:
    static constexpr std::uint64_t kFirst = 5'000 * kMillisecond;

    /// Polls 1 ms apart, then one this much later.
    void expect_step(std::uint64_t pause_ns, std::uint64_t cut_ns, std::uint64_t moved_ns,
                     std::uint64_t sweeps) {
        RingDriver driver;
        driver.card().follow_guest_clock();
        const auto clock = nic::make_guest_clock(driver.card(), kFirst);
        std::uint64_t now_ns = kFirst;
        for (int poll = 0; poll < 5; ++poll) {
            now_ns += kMillisecond;
            EXPECT_EQ(clock->follow(now_ns), 0U);
        }
        const std::uint64_t before_ns = driver.card().now_ns();
        const std::uint32_t before_us = driver.card().peek(REG_TIME_US);
        const std::uint64_t sweeps_before = driver.bench().journal().sweeps();
        const std::uint64_t cut = clock->follow(now_ns + pause_ns);
        trigger(driver.card().now_ns() > before_ns, "a poll after a pause");
        EXPECT_EQ(cut, cut_ns);
        const std::uint32_t moved_us = driver.card().peek(REG_TIME_US) - before_us;
        const auto expected_us = static_cast<std::uint32_t>(moved_ns / kMicrosecond);
        // The last pass may end up to 100 us later.
        EXPECT_GE(moved_us, expected_us);
        EXPECT_LE(moved_us, expected_us + 100);
        EXPECT_EQ(driver.bench().journal().sweeps() - sweeps_before, sweeps);
        EXPECT_EQ(driver.bench().journal().starts().size(), 1U) << "the CPU restarted";
        driver.finish(RingDriver::Chains::none);
    }
};

TEST_F(W_VHU_15, OneSecond) {
    expect_step(1'000 * kMillisecond, 900'000'000, 100 * kMillisecond, 10);
}
TEST_F(W_VHU_15, NeighborFiftyMilliseconds) {
    expect_step(50 * kMillisecond, 0, 50 * kMillisecond, 5);
}
TEST_F(W_VHU_15, NeighborHalfAMillisecond) {
    expect_step(kMillisecond / 2, 0, kMillisecond / 2, 0);
}

class W_CPU_21 : public Row {
  protected:
    enum class Moment : std::uint8_t { at_once, before_the_read, never };
    void expect_status(Moment moment, bool lost, std::uint32_t status) {
        Bench bench;
        bench.clear_start();
        EXPECT_EQ(bench.value(spec::reg(REG_HOST_STATUS)), 1U);
        bench.machine().run_until(kMillisecond);
        bool down = false;
        const auto cut = [&] {
            if (!down) {
                down = true;
                bench.machine().set_link(false, 0);
            }
        };
        bench.machine().restart_cpu(2);
        if (moment == Moment::at_once) {
            if (lost) {
                bench.machine().lose_next(EVENT_LINK);
            }
            cut();
        } else if (moment == Moment::before_the_read) {
            bench.on_before = [&](const nic::Access& access) {
                if (!access.write && access.address == spec::reg(REG_LINK_STATE) &&
                    bench.cpu().served() == EVENT_LINK) {
                    cut();
                }
            };
        }
        bench.machine().run_until(2 * kMillisecond);
        trigger(bench.journal().starts().size() == 2 && down == (moment != Moment::never),
                "the CPU restarts, and the link changes behind it or not at all");
        const auto& passes = bench.start(1).passes;
        const auto first =
            std::ranges::find(passes, std::optional<std::uint32_t>{EVENT_LINK}, &PassRecord::event);
        ASSERT_NE(first, passes.end());
        EXPECT_EQ(first->written(spec::reg(REG_HOST_STATUS)), Values{status});
        bench.drain();
        bench.finish();
    }
};

TEST_F(W_CPU_21, LinkDownAtOnce) { expect_status(Moment::at_once, false, 0); }
TEST_F(W_CPU_21, LinkDownBeforeItsRead) { expect_status(Moment::before_the_read, false, 0); }
TEST_F(W_CPU_21, LinkDownWithItsEventLost) { expect_status(Moment::at_once, true, 0); }
TEST_F(W_CPU_21, NeighborNoChange) { expect_status(Moment::never, false, 1); }

struct Pair {
    std::uint32_t first = 0;
    std::uint32_t second = 0;
};

std::vector<Pair> pairs_of_events() {
    std::vector<Pair> pairs;
    for (std::size_t i = 0; i < kWithLevel.size(); ++i) {
        for (std::size_t j = i + 1; j < kWithLevel.size(); ++j) {
            pairs.push_back({.first = kWithLevel.at(i), .second = kWithLevel.at(j)});
        }
    }
    return pairs;
}

std::string pair_name(const testing::TestParamInfo<Pair>& info) {
    return std::string{spec::kEventNames.at(info.param.first)} + "_" +
           std::string{spec::kEventNames.at(info.param.second)};
}

class W_LOP_19 : public Row, public testing::WithParamInterface<Pair> {
  protected:
    void expect_service(const std::vector<std::uint32_t>& events) {
        RingDriver::Setup setup;
        setup.without_enable = 0x1FF;
        setup.driver_ok = false;
        RingDriver driver{setup};
        Bench& bench = driver.bench();
        bench.suite().time().limit_lost_events(true);
        for (const std::uint32_t event : events) {
            driver.card().lose_next(event);
        }
        const std::uint64_t from_ns = driver.card().now_ns();
        for (const std::uint32_t event : events) {
            bench.change(event);
        }
        // DRIVER_OK of HOST meets the enable of QUEUE in some pairs, and queue 0 starts.
        trigger(bench.journal().losses() == events.size(), "these events are lost at one time");
        driver.run_for(20 * kMillisecond);
        for (const std::uint32_t event : events) {
            const std::uint32_t clear =
                spec::reg(event == EVENT_QUEUE ? REG_QUEUE_PENDING : REG_EV_PENDING);
            const auto& entries = bench.entries();
            const auto served = std::ranges::find_if(entries, [&](const nic::Observation& entry) {
                return entry.kind == Observed::write && entry.address == clear &&
                       entry.time_ns >= from_ns &&
                       (event == EVENT_QUEUE || entry.value == 1U << event);
            });
            ASSERT_NE(served, entries.end()) << spec::kEventNames.at(event);
            EXPECT_LE(served->time_ns, from_ns + (15 * kMillisecond))
                << spec::kEventNames.at(event);
        }
        const std::uint64_t longest = bench.suite().time().longest_loss_ns();
        EXPECT_GT(longest, 0U);
        EXPECT_LE(longest, 15 * kMillisecond);
        bench.finish();
    }
};

INSTANTIATE_TEST_SUITE_P(Events, W_LOP_19, testing::ValuesIn(pairs_of_events()), pair_name);
TEST_P(W_LOP_19, BothLost) { expect_service({GetParam().first, GetParam().second}); }

class W_LOP_19_One : public W_LOP_19 {};
INSTANTIATE_TEST_SUITE_P(Events, W_LOP_19_One,
                         testing::Values(Pair{.first = EVENT_HOST, .second = EVENT_HOST}),
                         pair_name);
TEST_P(W_LOP_19_One, NeighborOneLost) { expect_service({GetParam().first}); }

}  // namespace
}  // namespace directed
