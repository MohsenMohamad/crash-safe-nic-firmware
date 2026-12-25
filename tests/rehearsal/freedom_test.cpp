#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

#include "card.hpp"
#include "host/checks/check.hpp"
#include "host/checks/limits.hpp"
#include "host/checks/spec.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"
#include "play.hpp"
#include "tests/directed/traffic.hpp"

// No check rejects a right card and a right firmware, whichever of the freedoms of
// docs/verification/stage-2.md they use.
namespace rehearsal {
namespace {

using directed::Bytes;
using directed::Flow;
using directed::from_hex;
using directed::packet;
using nic::checks::CheckId;

std::vector<Bytes> commands(const nic::checks::spec::Numbers& sizes) {
    return {directed::set_promiscuous(1),
            directed::set_promiscuous(0),
            directed::set_all_multicast(2),
            directed::worked_example(),
            directed::mac_table(sizes.unicast, sizes.multicast),
            directed::mac_table(sizes.unicast + 1, sizes.multicast),
            directed::mac_table(51, sizes.multicast),
            directed::mac_table(682, 0),
            directed::set_address(directed::kB),
            directed::add_vlan(5),
            directed::add_vlan(4096),
            directed::delete_vlan(6),
            directed::set_pairs(static_cast<std::uint16_t>(sizes.pairs)),
            directed::rss_config(),
            directed::coalesce_tx(7, 90),
            directed::coalesce_rx(1, 2),
            from_hex("ff ff"),
            from_hex("02 07 00")};
}

/// Commands and frames of every kind, with frames that hold the old bank, a held old
/// generation, a change of the link and lost events.
void play_everything(Play& play, nic::Profile profile) {
    const auto sizes = nic::checks::spec::numbers(profile);
    const std::uint64_t held_ns = nic::checks::longest_dma_ns(profile);
    nic::checks::JudgedMachine& card = play.card();
    for (const Bytes& command : commands(sizes)) {
        card.receive(packet(Flow::f3), card.now_ns() + 2'500, held_ns);
        play.command(command);
        card.read_config();
        for (const Flow flow : directed::kFlows) {
            play.frame(packet(flow));
        }
        play.frame(directed::tagged(packet(Flow::f1), 5));
        play.frame(directed::plain_frame(directed::kA));
    }
    card.hold_old_generation(true);
    card.post_command(directed::add_vlan(9));
    play.run_for(300'000);
    card.set_link(false, 0);
    play.frame(packet(Flow::f1));
    play.run_for(12'000'000);
    card.lose_next(EVENT_TABLE);
    card.hold_old_generation(false);
    play.run_for(12'000'000);
    card.lose_next(EVENT_CTRL);
    play.command(directed::add_vlan(10));
    // Held while a frame holds the generation before the last one, too.
    card.receive(packet(Flow::f3), card.now_ns() + 2'500, held_ns);
    card.post_command(directed::add_vlan(11));
    play.run_for(50'000);
    card.hold_old_generation(true);
    play.run_for(300'000);
    card.hold_old_generation(false);
    play.run_for(300'000);
    card.set_misuse(1);
    card.set_misuse(3);
}

class Freedoms : public testing::TestWithParam<std::uint64_t> {};
INSTANTIATE_TEST_SUITE_P(Seeds, Freedoms, testing::Range(std::uint64_t{0}, std::uint64_t{16}));

TEST_P(Freedoms, PassEveryCheck) {
    for (const nic::Profile profile : {nic::Profile::primary, nic::Profile::small}) {
        Play play{{.defect = {}, .seed = GetParam()},
                  {.time_us = 0xFFFFF000,
                   .hw_id = {},
                   .interface_version = {},
                   .tbl_gen = 0xFFFFFFFE,
                   .cc_seq = 0xFFFE},
                  profile};
        play.card().suite().time().limit_lost_events(true);
        play_everything(play, profile);
        play.run_for(1'000'000);
        EXPECT_EQ(play.card().unfinished(), "");
        EXPECT_EQ(lines_of(play.finish()), "");
        EXPECT_EQ(play.card().suite().idle_checks(
                      {CheckId::harness, CheckId::registers, CheckId::loop, CheckId::time,
                       CheckId::trace, CheckId::host, CheckId::restart, CheckId::acknowledge,
                       CheckId::bank, CheckId::window, CheckId::classifier}),
                  "");
    }
}

}  // namespace
}  // namespace rehearsal
