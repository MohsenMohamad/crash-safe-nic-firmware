#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "bench.hpp"
#include "driver.hpp"
#include "host/checks/spec.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/settings.h"
#include "interface/testbench.hpp"
#include "ring_driver.hpp"
#include "ring_row.hpp"
#include "rings.hpp"
#include "traffic.hpp"

// Commands through the control queue, and frames that hold a generation until their chain
// has ended: W-CTL-24, W-SET-03 to W-SET-07, W-SET-15, W-SET-16, W-SET-20.
namespace directed {
namespace {

namespace spec = nic::checks::spec;
using nic::DmaStep;
using nic::Observed;

constexpr std::uint32_t kControlQueue = 8;
constexpr std::uint64_t kLongDma = 200'000;

/// Whether the last CC_DONE is in the pass of the last COMMIT.
bool completed_in_the_pass_of_commit(const std::vector<nic::Observation>& entries) {
    bool committed = false;
    bool together = false;
    for (const nic::Observation& entry : entries) {
        if (entry.kind == Observed::pass_begin) {
            committed = false;
        } else if (entry.kind == Observed::write && entry.address == spec::reg(REG_TBL_CTL) &&
                   entry.value == 2) {
            committed = true;
        } else if (entry.kind == Observed::write && entry.address == spec::reg(REG_CC_DONE)) {
            together = committed;
        }
    }
    return together;
}

class HeldRow : public RingRow {
  protected:
    static Times completions(const RingDriver& driver) {
        return driver.record().times(Observed::write, spec::reg(REG_CC_DONE));
    }
    static Values answers(const RingDriver& driver) {
        return driver.record().values(Observed::write, spec::reg(REG_CC_DONE));
    }
    /// When the first status byte since the mark became visible.
    static std::uint64_t status_ns(const RingDriver& driver) {
        const Times writes = driver.record().times(Observed::guest_write, kControlQueue);
        return writes.empty() ? 0 : writes.front();
    }
    static std::uint32_t outcome(const RingDriver& driver, std::uint64_t frame) {
        return driver.record().outcome(frame).value_or(0xFFFFFFFF);
    }
    static void prepare(RingDriver& driver, const std::vector<Bytes>& commands) {
        for (const Bytes& command : commands) {
            EXPECT_EQ(driver.command(command), kOk) << "the setup of the row";
        }
    }
};

class W_CTL_24 : public HeldRow {
  protected:
    /// The command of R in readable descriptors of these sizes, and the status byte.
    void expect_accepted(const std::vector<std::uint32_t>& sizes) {
        RingDriver driver;
        const Bytes command = rss_config();
        ASSERT_EQ(command.size(), 309U);
        driver.memory().write(buffer(kControlQueue, 0), joined({command, {0xFF}}));
        std::vector<Descriptor> chain;
        std::uint64_t address = buffer(kControlQueue, 0);
        for (const std::uint32_t size : sizes) {
            chain.push_back({.address = address, .length = size, .flags = 0, .next = 0});
            address += size;
        }
        chain.push_back({.address = address, .length = 1, .flags = kWritable, .next = 0});
        driver.memory().offer(kControlQueue, 0, chain);
        ring(driver, kControlQueue, "R in this many pieces");
        driver.run_for(2 * kMillisecond);
        EXPECT_EQ(driver.memory().read(buffer(kControlQueue, 0) + 309, 1), Bytes{0});
        EXPECT_EQ(driver.memory().element(kControlQueue, 0), (Element{.head = 0, .length = 1}));
        const auto word = [&](std::uint32_t offset) { return driver.card().active_word(offset); };
        EXPECT_EQ(word(SET_RSS), 0x00007F01U);
        EXPECT_EQ(word(SET_HASH_TYPES), 0x3FU);
        EXPECT_EQ(word(SET_PAIRS), 1U);
        EXPECT_EQ(word(0x020), 0xDA565A6DU);
        EXPECT_EQ(word(0x044), 0xFA01ACBEU);
        for (std::uint32_t offset = 0x100; offset < 0x180; offset += 4) {
            EXPECT_EQ(word(offset), 0x03020100U) << "offset " << offset;
        }
        driver.finish();
    }
};

TEST_F(W_CTL_24, OnePiece) { expect_accepted({309}); }
TEST_F(W_CTL_24, SixPieces) { expect_accepted({2, 8, 256, 2, 1, 40}); }
TEST_F(W_CTL_24, AllDescriptors) {
    std::vector<std::uint32_t> sizes(54, 2);
    sizes.resize(255, 1);
    expect_accepted(sizes);
}
TEST_F(W_CTL_24, NeighborEmptyPiecesBetween) {
    expect_accepted({2, 0, 8, 0, 256, 0, 2, 0, 1, 0, 40, 0});
}

class W_SET_03 : public HeldRow {};

TEST_F(W_SET_03, LinkPassComesFirst) {
    RingDriver driver;
    driver.latencies().set(0, DmaStep::data, kLongDma);
    const std::uint32_t before = driver.generation();
    driver.receive(numbered_frame(60, 0));
    driver.post(set_promiscuous(0));
    driver.run_to(50'000);
    driver.card().set_link(false, 0);
    driver.run_to(200'900);
    trigger(driver.generation() == before + 1, "a COMMIT while a frame holds the old settings");
    EXPECT_EQ(driver.card().peek(REG_TBL_OLDEST), before);
    const auto status = driver.record().of(Observed::write, spec::reg(REG_HOST_STATUS));
    ASSERT_EQ(status.size(), 1U);
    EXPECT_EQ(status.front().value, 0U);
    EXPECT_EQ(completions(driver), Times{});
    driver.run_to(kMillisecond);
    EXPECT_EQ(driver.record().times(Observed::level, spec::reg(REG_TBL_OLDEST)), Times{201'000});
    EXPECT_EQ(answers(driver), Values{0x00000001});
    driver.finish();
}

TEST_F(W_SET_03, NeighborNoFrame) {
    RingDriver driver;
    driver.post(set_promiscuous(0));
    driver.run_to(kMillisecond);
    trigger(driver.bench().commands() == 1, "the command was in the slot");
    EXPECT_EQ(answers(driver), Values{0x00000001});
    EXPECT_TRUE(completed_in_the_pass_of_commit(driver.bench().entries()));
    driver.finish();
}

class W_SET_04 : public HeldRow {};

TEST_F(W_SET_04, NewFramesDoNotDelayTheEnd) {
    RingDriver driver;
    driver.latencies().set(0, DmaStep::data, kLongDma);
    const std::uint32_t before = driver.generation();
    const std::uint64_t from_ns = driver.card().now_ns();
    for (std::uint32_t i = 0; i < 200; ++i) {
        driver.card().receive(numbered_frame(60, static_cast<std::uint8_t>(i)),
                              from_ns + (5'000 * std::uint64_t{i}), 0);
    }
    driver.run_to(400'000);
    driver.post(set_promiscuous(0));
    driver.run_to(2 * kMillisecond);
    // A command that comes too late is one for CHK-TIME.
    while (completions(driver).empty() && driver.card().now_ns() < from_ns + (40 * kMillisecond)) {
        driver.run_for(kMillisecond);
    }
    const Times commits = driver.record().times(Observed::write, spec::reg(REG_TBL_CTL));
    ASSERT_EQ(commits.size(), 2U);  // BEGIN and COMMIT
    std::uint64_t last_of_the_old_ns = 0;
    std::uint32_t newer = 0;
    for (std::uint32_t frame = 0; frame < 200; ++frame) {
        const auto begins = driver.record().of(Observed::classify_begin, frame);
        const Times ends = driver.record().times(Observed::frame_end, frame);
        ASSERT_EQ(begins.size(), 1U);
        ASSERT_EQ(ends.size(), 1U);
        // A frame that starts at the time of the COMMIT comes behind it.
        const bool late = (5'000 * std::uint64_t{frame}) >= commits[1];
        EXPECT_EQ(begins.front().value, before + (late ? 1 : 0)) << "frame " << frame;
        newer += late ? 1 : 0;
        last_of_the_old_ns = late ? last_of_the_old_ns : std::max(last_of_the_old_ns, ends[0]);
    }
    trigger(newer > 100, "frames arrive on both sides of the COMMIT");
    ASSERT_EQ(completions(driver).size(), 1U);
    EXPECT_GE(completions(driver)[0], last_of_the_old_ns);
    EXPECT_LE(completions(driver)[0], last_of_the_old_ns + (10 * kMillisecond));
    driver.finish();
}

TEST_F(W_SET_04, NeighborNoFrame) {
    RingDriver driver;
    driver.run_to(400'000);
    driver.post(set_promiscuous(0));
    driver.run_to(2 * kMillisecond);
    trigger(driver.bench().commands() == 1, "the command was in the slot");
    EXPECT_TRUE(completed_in_the_pass_of_commit(driver.bench().entries()));
    driver.finish();
}

/// F3 goes to virtqueue 6 and takes 200 us. The command comes at the same time.
class SteeringRow : public HeldRow {
  protected:
    void expect_steering(const std::vector<Bytes>& commands, std::uint32_t queue_behind,
                         std::uint32_t pairs_behind = 0) {
        RingDriver driver;
        prepare(driver, {set_pairs(4), rss_config()});
        driver.latencies().set(6, DmaStep::data, kLongDma);
        const std::uint32_t before = driver.generation();
        driver.mark();
        const std::uint64_t held = driver.receive(packet(Flow::f3));
        for (const Bytes& command : commands) {
            EXPECT_EQ(driver.command(command), kOk);
        }
        trigger(driver.generation() == before + commands.size(), "F3 holds the old settings");
        EXPECT_EQ(outcome(driver, held), 6U);
        const Times returned = driver.record().times(Observed::used_index, 6);
        ASSERT_EQ(returned.size(), 1U);
        EXPECT_GT(status_ns(driver), returned[0]);
        const std::uint64_t next = driver.receive(packet(Flow::f3));
        driver.run_for(kMillisecond);
        EXPECT_EQ(outcome(driver, next), queue_behind);
        if (pairs_behind != 0) {
            EXPECT_EQ(driver.card().active_word(SET_PAIRS), pairs_behind);
        }
        driver.finish();
    }
};

class W_SET_05 : public SteeringRow {};
TEST_F(W_SET_05, FewerPairs) { expect_steering({set_pairs(2)}, 2); }
TEST_F(W_SET_05, NeighborAsManyPairs) { expect_steering({set_pairs(4)}, 6); }

class W_SET_06 : public SteeringRow {};
TEST_F(W_SET_06, OtherTable) {
    RssCommand zeros_only;
    zeros_only.entry = [](std::uint32_t) { return 0U; };
    expect_steering({rss_config(zeros_only)}, 0);
}
TEST_F(W_SET_06, NeighborTableBehindFewerPairs) {
    expect_steering({set_pairs(2), rss_config()}, 6, 2);
}

class W_SET_07 : public HeldRow {
  protected:
    void expect_generations(std::uint32_t first, std::uint32_t held, std::uint32_t next) {
        RingDriver::Setup setup;
        setup.options.tbl_gen = first;
        RingDriver driver{setup};
        prepare(driver, {set_pairs(4)});
        driver.latencies().set(6, DmaStep::data, kLongDma);
        driver.mark();
        const std::uint64_t frame = driver.receive(packet(Flow::f3));
        driver.post(set_pairs(1));
        driver.run_to(200'900);
        trigger(outcome(driver, frame) == 0xFFFFFFFF && driver.bench().commits().size() == 2,
                "a COMMIT while F3 is in flight");
        const auto begins =
            driver.record().of(Observed::classify_begin, static_cast<std::uint32_t>(frame));
        ASSERT_EQ(begins.size(), 1U);
        EXPECT_EQ(begins.front().value, held);
        EXPECT_EQ(driver.generation(), next);
        EXPECT_EQ(driver.card().peek(REG_TBL_OLDEST), held);
        EXPECT_EQ(completions(driver), Times{});
        driver.run_to(kMillisecond);
        const Times returned = driver.record().times(Observed::used_index, 6);
        ASSERT_EQ(returned.size(), 1U);
        ASSERT_EQ(completions(driver).size(), 1U);
        EXPECT_GE(completions(driver)[0], returned[0]);
        EXPECT_GT(status_ns(driver), returned[0]);
        driver.finish();
    }
};

TEST_F(W_SET_07, GenerationWraps) { expect_generations(0xFFFFFFFE, 0xFFFFFFFF, 0); }
TEST_F(W_SET_07, NeighborNoWrap) { expect_generations(5, 6, 7); }

class W_SET_15 : public HeldRow {
  protected:
    static void receive_lengths(RingDriver& driver) {
        std::uint8_t index = 0;
        for (const std::size_t size : {13U, 14U, 1'518U, 1'519U}) {
            driver.receive(numbered_frame(size, index++));
            driver.run_for(10 * kMicrosecond);
        }
    }
};

TEST_F(W_SET_15, Lengths) {
    RingDriver driver;
    receive_lengths(driver);
    trigger(driver.counter(kReceived) == 4, "frames of 13 to 1,519 bytes");
    EXPECT_EQ(driver.counter(kDelivered), 2U);
    EXPECT_EQ(driver.counter(kDropLength), 2U);
    EXPECT_EQ(driver.memory().used(0), 2U);
    EXPECT_EQ(driver.memory().element(0, 0), (Element{.head = 0, .length = 26}));
    EXPECT_EQ(driver.memory().element(0, 1), (Element{.head = 1, .length = 1'530}));
    driver.finish();
}

TEST_F(W_SET_15, NeighborLinkDown) {
    RingDriver driver;
    driver.card().set_link(false, 0);
    receive_lengths(driver);
    trigger(driver.counter(kReceived) == 4, "the same frames without a link");
    EXPECT_EQ(driver.counter(kDelivered), 0U);
    EXPECT_EQ(driver.counter(kDropLength), 2U);
    EXPECT_EQ(driver.counter(kDropLink), 2U);
    driver.finish(RingDriver::Chains::none);
}

class W_SET_16 : public HeldRow {
  protected:
    static RingDriver::Setup first_head(std::uint16_t head) {
        RingDriver::Setup setup;
        setup.prepare = [head](GuestMemory& memory) { memory.put(0, 0, head); };
        return setup;
    }
    /// The frames and the firmware at this time after the mark, in the order of the record.
    static std::vector<std::string> events_at(const RingDriver& driver, std::uint64_t time_ns) {
        std::vector<std::string> events;
        for (const nic::Observation& entry : driver.record().at(time_ns)) {
            if (entry.kind == Observed::classify_begin) {
                events.push_back(std::format("frame {} starts", entry.address));
            } else if (entry.kind == Observed::classify_end) {
                events.push_back(std::format("frame {} is classified", entry.address));
            } else if (entry.kind == Observed::frame_end) {
                events.push_back(
                    std::format("frame {} ends with {:#x}", entry.address, entry.value));
            } else if (entry.kind == Observed::read || entry.kind == Observed::write) {
                events.emplace_back("access");
            }
        }
        return events;
    }
    /// Both arrive 1,000 from now. Ends long after them.
    void two_at_one_time(RingDriver& driver, std::string_view what) {
        driver.mark();
        const std::uint64_t arrival_ns = driver.card().now_ns() + kMicrosecond;
        for (std::uint8_t i = 0; i < 2; ++i) {
            driver.card().receive(numbered_frame(64, i), arrival_ns, 0);
        }
        driver.run_to(kMicrosecond);
        trigger(driver.record().count(Observed::pass_begin) == 0, what);
        driver.run_to(11 * kMicrosecond);
    }
    static Values two_frames(RingDriver& driver) {
        Values outcomes;
        for (std::uint8_t i = 0; i < 2; ++i) {
            const std::uint64_t frame = driver.receive(numbered_frame(64, i));
            driver.run_for(10 * kMicrosecond);
            outcomes.push_back(outcome(driver, frame));
        }
        return outcomes;
    }
};

TEST_F(W_SET_16, BadHead) {
    RingDriver driver{first_head(256)};
    EXPECT_EQ(two_frames(driver), (Values{kRingError, kNoQueue}));
    trigger(driver.counter(kReceived) == 2, "two frames for a queue with a bad ring");
    expect_error(driver, 0, 2);
    driver.finish(RingDriver::Chains::none);
}

TEST_F(W_SET_16, NeighborLastHead) {
    RingDriver driver{first_head(255)};
    EXPECT_EQ(two_frames(driver), (Values{0, 0}));
    trigger(driver.counter(kReceived) == 2, "two frames for a good ring");
    expect_running(driver, 0);
    driver.finish();
}

TEST_F(W_SET_16, BadHeadAtOneTime) {
    RingDriver driver{first_head(256)};
    two_at_one_time(driver, "two frames at one time for a bad ring while the CPU waits");
    // The first frame raises QUEUE, and the pass that this makes due comes before an arrival.
    EXPECT_EQ(events_at(driver, kMicrosecond),
              (std::vector<std::string>{"frame 0 starts", "frame 0 is classified",
                                        "frame 0 ends with 0x10a", "access", "frame 1 starts",
                                        "frame 1 is classified", "frame 1 ends with 0x106"}));
    EXPECT_EQ(events_at(driver, kMicrosecond + 100), std::vector<std::string>{"access"});
    const Values pending = driver.record().values(Observed::read, spec::reg(REG_EV_PENDING));
    ASSERT_FALSE(pending.empty());
    EXPECT_EQ(pending[0], 1U << EVENT_QUEUE);
    EXPECT_EQ(driver.counter(kReceived), 2U);
    expect_error(driver, 0, 2);
    driver.finish(RingDriver::Chains::none);
}

TEST_F(W_SET_16, NeighborLastHeadAtOneTime) {
    RingDriver driver{first_head(255)};
    two_at_one_time(driver, "two frames at one time for a good ring while the CPU waits");
    EXPECT_EQ(events_at(driver, kMicrosecond),
              (std::vector<std::string>{"frame 0 starts", "frame 0 is classified", "frame 1 starts",
                                        "frame 1 is classified"}));
    EXPECT_EQ((Values{outcome(driver, 0), outcome(driver, 1)}), (Values{0, 0}));
    EXPECT_EQ(driver.record().count(Observed::pass_begin), 0U);
    EXPECT_EQ(driver.counter(kReceived), 2U);
    expect_running(driver, 0);
    driver.finish();
}

class W_SET_20 : public HeldRow {};

TEST_F(W_SET_20, EveryCommandWaits) {
    const Bytes no_coalescing = zeros(8);
    const std::vector<Bytes> commands = {set_promiscuous(1),
                                         set_all_multicast(1),
                                         mac_table(1, 2),
                                         set_address(kA),
                                         add_vlan(5),
                                         add_vlan(5),
                                         delete_vlan(5),
                                         set_pairs(2),
                                         rss_config(),
                                         joined({{6, 0}, no_coalescing}),
                                         joined({{6, 1}, no_coalescing})};
    RingDriver driver;
    driver.latencies().set(0, DmaStep::data, kLongDma);
    std::uint8_t index = 0;
    for (const Bytes& command : commands) {
        const std::uint32_t before = driver.generation();
        driver.mark();
        const std::uint64_t frame = driver.receive(numbered_frame(60, index));
        EXPECT_EQ(driver.command(command), kOk) << "command " << int{index};
        driver.run_for(2 * kLongDma);
        EXPECT_EQ(outcome(driver, frame), 0U);
        EXPECT_EQ(driver.generation(), before + 1) << "command " << int{index};
        const Times returned = driver.record().times(Observed::used_index, 0);
        ASSERT_FALSE(returned.empty());
        ASSERT_EQ(completions(driver).empty(), false);
        EXPECT_GE(completions(driver).back(), returned.back()) << "command " << int{index};
        EXPECT_EQ(answers(driver).back() >> 16U, kOk);
        ++index;
    }
    trigger(driver.bench().commits().size() == commands.size(), "each command was committed");
    driver.finish();
}

TEST_F(W_SET_20, NeighborRejectedCommand) {
    RingDriver driver;
    driver.latencies().set(0, DmaStep::data, kLongDma);
    const std::uint32_t before = driver.generation();
    driver.receive(numbered_frame(60, 0));
    driver.post(add_vlan(4'096));
    driver.run_to(kMillisecond);
    trigger(driver.bench().commands() == 1, "the command was in the slot");
    ASSERT_EQ(completions(driver).size(), 1U);
    EXPECT_EQ(answers(driver)[0] >> 16U, kErr);
    EXPECT_LT(completions(driver)[0], driver.record().times(Observed::used_index, 0).at(0));
    EXPECT_EQ(driver.status(), kErr);
    EXPECT_EQ(driver.generation(), before);
    driver.finish();
}

}  // namespace
}  // namespace directed
