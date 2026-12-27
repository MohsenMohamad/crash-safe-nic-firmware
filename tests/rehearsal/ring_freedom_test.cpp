#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

#include "host/checks/check.hpp"
#include "host/checks/limits.hpp"
#include "host/checks/spec.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"
#include "play.hpp"
#include "ring_play.hpp"
#include "tests/directed/rings.hpp"
#include "tests/directed/traffic.hpp"

// No check rejects a right card and a right firmware with rings, whichever of the freedoms
// of docs/verification/stage-3.md they use.
namespace rehearsal {
namespace {

using directed::Bytes;
using directed::Flow;
using directed::numbered_frame;
using directed::packet;
using nic::checks::CheckId;

/// Frames of every length and layout in both directions, over each pair.
void play_traffic(RingPlay& play) {
    nic::checks::JudgedMachine& card = play.card();
    auto& memory = play.memory();
    std::uint8_t index = 0;
    for (const std::size_t size : {14U, 60U, 1'514U, 1'518U}) {
        for (std::uint32_t queue = 1; queue < play.control(); queue += 2) {
            play.offer(queue, numbered_frame(size, index++));
            play.transmit(queue, numbered_frame(60, index++));
        }
        for (const Flow flow : directed::kFlows) {
            card.receive(packet(flow), card.now_ns() + (std::uint64_t{700} * index),
                         std::uint64_t{50} * index);
        }
        play.run_for(300'000);
        play.refill();
    }
    play.settle();
    // Split into pieces, with an indirect table, and of a wrong length.
    const std::uint64_t place = directed::buffer(1, 7);
    memory.write(place, directed::with_header(numbered_frame(1'000, 9)));
    memory.offer(1, 0,
                 {{.address = place, .length = 5},
                  {.address = place + 5, .length = 7},
                  {.address = place + 12, .length = 0},
                  {.address = place + 12, .length = 1'000}});
    memory.offer(1, 5, {{.address = place, .length = 12 + 13}});
    memory.offer(1, 6, {{.address = place, .length = 1'012}});
    card.ring_doorbell(1);
    play.settle();
}

/// The limiter, frames without a buffer, buffers that are too small, and a link that goes
/// down while frames wait.
void play_shortage(RingPlay& play) {
    nic::checks::JudgedMachine& card = play.card();
    auto& memory = play.memory();
    for (std::uint8_t i = 0; i < 6; ++i) {
        play.offer(1, numbered_frame(1'518, i));
        play.offer(3, numbered_frame(1'200, i));
    }
    card.ring_doorbell(1);
    card.ring_doorbell(3);
    play.run_for(1'500'000);
    card.set_link(false, 0);
    card.receive(packet(Flow::f1), card.now_ns(), 0);
    play.run_for(2'000'000);
    card.set_link(true, 1'000'000);
    play.settle();
    // The first buffers of a queue get used, and then none is left.
    for (int i = 0; i < 300; ++i) {
        card.receive(directed::plain_frame(directed::kBroadcast), card.now_ns() + 100, 0);
        play.run_for(2'000);
    }
    play.settle();
    memory.set_flags(0, 1);
    memory.offer_receive(0, 0, 70);
    memory.offer_receive(0, 1, 72);
    for (int i = 0; i < 3; ++i) {
        card.receive(directed::plain_frame(directed::kBroadcast), card.now_ns() + 100, 0);
    }
    play.settle();
    memory.set_flags(0, 0);
}

void play_commands(RingPlay& play, const nic::checks::spec::Numbers& sizes) {
    nic::checks::JudgedMachine& card = play.card();
    for (const Bytes& command :
         {directed::set_promiscuous(1), directed::worked_example(),
          directed::mac_table(sizes.unicast, sizes.multicast), directed::set_address(directed::kB),
          directed::add_vlan(5), directed::add_vlan(4'096), directed::rss_config(),
          Bytes{0xFF, 0xFF}, Bytes{2, 7, 0}}) {
        card.receive(packet(Flow::f3), card.now_ns() + 2'500, 2'000);
        play.command(command);
        play.transmit(1, numbered_frame(60, 1));
        card.read_config();
    }
    play.settle();
    play.refill();
}

class RingFreedoms : public testing::TestWithParam<std::uint64_t> {};
INSTANTIATE_TEST_SUITE_P(Seeds, RingFreedoms, testing::Range(std::uint64_t{0}, std::uint64_t{16}));

TEST_P(RingFreedoms, ResetWithoutAQueue) {
    for (const nic::Profile profile : {nic::Profile::primary, nic::Profile::small}) {
        RingPlay play{{.habits = {.defect = {}, .seed = GetParam(), .part = 1},
                       .options = {.hw_id = {}, .interface_version = {}, .tbl_gen = 0xFFFFFFFD},
                       .profile = profile,
                       .enabled = 0}};
        nic::checks::JudgedMachine& card = play.card();
        for (int round = 0; round < 3; ++round) {
            card.post_command(directed::worked_example());
            card.receive(packet(Flow::f1), card.now_ns() + 1'000, 3'000);
            play.run_for(30'000'000);
            card.receive(packet(Flow::f1), card.now_ns(), 4'000);
            card.request_reset();
            play.run_for(round == 1 ? 1'000'000 : 21'000'000);
            card.set_driver_ok(kAllFeatures);
        }
        play.run_for(1'000'000);
        for (std::uint32_t queue = 0; queue <= play.control(); ++queue) {
            card.set_host_enable(queue, true);
        }
        play.run_for(100'000);
        play_traffic(play);
        play.run_for(1'000'000);
        EXPECT_EQ(play.card().unfinished(), "");
        EXPECT_EQ(lines_of(play.finish()), "");
    }
}

TEST_P(RingFreedoms, OperationsThatEndLate) {
    constexpr auto kStuck = nic::DmaTiming::STUCK;
    RingPlay play{
        {.habits = {.defect = {}, .seed = GetParam(), .part = 1}, .options = {}, .enabled = 0x1F7}};
    nic::checks::JudgedMachine& card = play.card();
    card.allow_slow_dma();
    int finished = 0;
    const auto newest = [&] { return card.suite().timeline().rings.next_chain() - 1; };
    for (const nic::DmaStep step :
         {nic::DmaStep::data, nic::DmaStep::element, nic::DmaStep::index}) {
        for (const std::uint32_t queue : {0U, 1U}) {
            play.latency().set(queue, step, kStuck);
            if (queue == 0) {
                card.receive(packet(Flow::f1), card.now_ns() + 100, 0);
            } else {
                play.transmit(1, numbered_frame(500, 1));
            }
            play.run_for(700'000);
            play.latency().clear();
            play.transmit(1, numbered_frame(60, 2));
            // Its place in the ring waits for the one before it.
            card.receive(packet(Flow::f1), card.now_ns() + 100, 0);
            play.run_for(700'000);
            for (std::uint64_t chain = newest() + 1; chain-- > 0;) {
                const auto* open = card.suite().timeline().rings.chain(queue, chain);
                if (open == nullptr) {
                    continue;
                }
                const auto& operation = open->operation(step);
                if (operation && !operation->end_ns && operation->own_end_ns == kStuck) {
                    card.finish_dma(chain, step);
                    ++finished;
                }
            }
            play.run_for(700'000);
            play.refill();
        }
    }
    // Queue 3 is off.
    card.receive(packet(Flow::f1), card.now_ns(), 0);
    play.offer(3, numbered_frame(60, 3));
    card.ring_doorbell(3);
    play.run_for(1'000'000);
    EXPECT_EQ(finished, 6);
    EXPECT_EQ(play.card().unfinished(), "");
    EXPECT_EQ(lines_of(play.finish()), "");
}

TEST_P(RingFreedoms, MemoryThatIsReplaced) {
    RingPlay play{{.habits = {.defect = {}, .seed = GetParam(), .part = 1}, .options = {}}};
    nic::checks::JudgedMachine& card = play.card();
    play.transmit(1, numbered_frame(1'000, 1));
    play.transmit(1, numbered_frame(700, 2));
    card.receive(packet(Flow::f1), card.now_ns(), 0);
    card.receive(packet(Flow::f3), card.now_ns() + 500, 0);
    play.run_for(400);
    // The same bytes at the same guest addresses, but in another place of the host.
    directed::GuestMemory other = play.memory();
    card.set_memory(other.regions());
    card.receive(packet(Flow::f1), card.now_ns() + 300, 0);
    card.receive(packet(Flow::f2), card.now_ns() + 1'900, 0);
    play.run_for(3'000'000);
    other.offer_transmit(1, 9, numbered_frame(900, 3));
    card.ring_doorbell(1);
    card.receive(packet(Flow::f3), card.now_ns(), 0);
    play.run_for(3'000'000);
    EXPECT_EQ(play.card().unfinished(), "");
    EXPECT_EQ(lines_of(play.finish()), "");
}

TEST_P(RingFreedoms, PassEveryCheck) {
    for (const nic::Profile profile : {nic::Profile::primary, nic::Profile::small}) {
        RingPlay play{{.habits = {.defect = {}, .seed = GetParam(), .part = 1},
                       .options = {},
                       .profile = profile,
                       .base = 0xFFF0}};
        const auto sizes = nic::checks::spec::numbers(profile);
        play_commands(play, sizes);
        play_traffic(play);
        play_shortage(play);
        // The last one has a bad ring.
        play.memory().put(1, play.memory().available(1), 300);
        play.memory().set_available(1, static_cast<std::uint16_t>(play.memory().available(1) + 1));
        play.card().ring_doorbell(1);
        play.run_for(1'000'000);
        EXPECT_EQ(play.card().unfinished(), "");
        EXPECT_EQ(lines_of(play.finish()), "");
        EXPECT_EQ(play.card().suite().idle_checks({CheckId::ring, CheckId::chain, CheckId::dma,
                                                   CheckId::count, CheckId::notify, CheckId::queue,
                                                   CheckId::rate}),
                  "");
    }
}

}  // namespace
}  // namespace rehearsal
