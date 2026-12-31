#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <random>
#include <string>
#include <tuple>
#include <utility>

#include "host/checks/check.hpp"
#include "host/checks/invariants.hpp"
#include "host/checks/spec.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"
#include "play.hpp"
#include "ring_play.hpp"
#include "tests/directed/rings.hpp"
#include "tests/directed/traffic.hpp"

// No check rejects a right card and a right firmware while a host stops, starts and resets
// queues at any moment, with operations that get stuck, late ones and lost events, and from
// part 3 on with any setting of the coalescing.
namespace rehearsal {
namespace {

using directed::numbered_frame;
using directed::packet;
using nic::checks::CheckId;

constexpr std::uint64_t kStuck = nic::DmaTiming::STUCK;

/// Offers something new to do. Any of it may meet a queue in any state.
class AnyHost {
  public:
    AnyHost(RingPlay& play, const Habits& habits)
        : play_{&play}, random_{habits.seed}, coalesces_{habits.card_coalesces()} {}

    void act() {
        nic::checks::JudgedMachine& card = play_->card();
        const std::uint32_t queue = any(play_->control() + 1);
        switch (any(coalesces_ ? 18 : 12)) {
            case 0:
            case 1:
                card.set_host_enable(queue, false);
                break;
            case 2:
            case 3:
            case 4:
                card.set_host_enable(queue, true);
                break;
            case 5:
            case 6:
                transmit();
                break;
            case 7:
            case 8:
                card.receive(packet(directed::kFlows.at(any(directed::kFlows.size()))),
                             card.now_ns() + any(2'000), any(2'000));
                break;
            case 9:
                command();
                break;
            case 10:
                stick(queue);
                break;
            case 12:
            case 13:
                coalesce();
                break;
            case 14:
                card.expire_coalescing(queue);
                break;
            case 15:
                play_->memory().set_flags(queue, static_cast<std::uint16_t>(any(2)));
                break;
            case 16:
            case 17:
                // Several chains for one notification.
                transmit();
                transmit();
                break;
            default:
                disturb();
                break;
        }
    }
    /// The host does something between two accesses of a pass, most often right before a
    /// queue command.
    void interrupt(const nic::Access& access, nic::Stimulus& card) {
        const auto place = nic::checks::spec::queue_register(access.address, play_->control() + 1);
        const bool command = access.write && place && place->offset == REG_Q_CMD;
        if (any(command ? 4 : 400) != 0) {
            return;
        }
        const std::uint32_t queue = command ? place->queue : any(play_->control() + 1);
        switch (any(7)) {
            case 0:
                card.request_reset();
                break;
            case 4:
                card.set_link(any(2) == 0, 10'000'000);
                break;
            case 1:
            case 2:
                card.set_host_enable(queue, false);
                break;
            case 3:
                finish_oldest(queue, card);
                break;
            default:
                card.set_host_enable(queue, true);
                break;
        }
    }
    /// Everything works again, and every queue is on.
    void calm() {
        play_->latency().clear();
        for (std::uint32_t queue = 0; queue <= play_->control(); ++queue) {
            play_->memory().set_flags(queue, 0);
            play_->card().set_host_enable(queue, true);
        }
    }
    [[nodiscard]] std::uint32_t any(std::uint64_t below) {
        return static_cast<std::uint32_t>(random_() % below);
    }

  private:
    /// One late operation ends.
    void finish_oldest(std::uint32_t queue, nic::Stimulus& card) {
        const auto& chains = play_->card().suite().timeline().rings.queues()[queue].chains;
        for (const nic::DmaStep step : {nic::DmaStep::data, nic::DmaStep::status,
                                        nic::DmaStep::element, nic::DmaStep::index}) {
            if (!chains.empty() && chains.front().operation(step) &&
                !chains.front().is_over(step)) {
                card.finish_dma(chains.front().number, step);
                return;
            }
        }
    }
    void transmit() {
        const std::uint32_t queue = 1 + (2 * any(play_->control() / 2));
        const std::uint32_t frames = 1 + any(3);
        const auto& memory = play_->memory();
        for (std::uint32_t i = 0; i < frames; ++i) {
            // A driver with no free descriptor waits.
            const auto open =
                static_cast<std::uint16_t>(memory.available(queue) - memory.used(queue));
            if (open >= memory.ring_size()) {
                break;
            }
            play_->offer(queue, numbered_frame(any(4) == 0 ? 13 : 60 + any(1'459), number_++));
        }
        play_->card().ring_doorbell(queue);
    }
    /// Most often a setting that waits, now and then one that is off.
    void coalesce() {
        const std::uint32_t packets = any(6);
        const std::uint32_t usecs = any(8) == 0 ? 0xFFFFFFFF : any(4) * any(100);
        command(any(2) == 0 ? directed::coalesce_tx(packets, usecs)
                            : directed::coalesce_rx(packets, usecs));
    }
    void command() {
        const std::array commands = {directed::worked_example(), directed::set_promiscuous(1),
                                     directed::rss_config(), directed::Bytes{2, 7, 0}};
        command(commands.at(any(commands.size())));
    }
    void command(const directed::Bytes& bytes) {
        // The driver reuses the place only when its last command has ended.
        const std::uint32_t control = play_->control();
        if (play_->memory().used(control) == play_->memory().available(control)) {
            play_->offer_command(bytes);
        }
        play_->card().ring_doorbell(control);
    }
    void stick(std::uint32_t queue) {
        if (any(2) == 0) {
            play_->latency().clear();
            return;
        }
        play_->latency().set(queue, static_cast<nic::DmaStep>(any(4)), kStuck);
    }
    void disturb() {
        nic::checks::JudgedMachine& card = play_->card();
        switch (any(5)) {
            case 4:
                break_ring(1 + any(2));
                break;
            case 0:
                card.lose_next(EVENT_QUEUE);
                break;
            case 1:
                card.set_link(any(2) == 0, 10'000'000);
                break;
            case 2:
                play_->refill();
                break;
            default:
                card.hold_old_generation(any(2) == 0);
                break;
        }
    }

    /// A head outside the ring.
    void break_ring(std::uint32_t queue) {
        directed::GuestMemory& memory = play_->memory();
        if (static_cast<std::uint16_t>(memory.available(queue) - memory.used(queue)) <
            memory.ring_size()) {
            memory.put(queue, memory.available(queue), 300);
            memory.set_available(queue, static_cast<std::uint16_t>(memory.available(queue) + 1));
            play_->card().ring_doorbell(queue);
        }
    }

    RingPlay* play_;
    std::mt19937_64 random_;
    std::uint8_t number_ = 0;
    bool coalesces_;
};

/// A seed, and the parts of stage 3 that both and that the card alone have. In the middle one
/// the firmware is behind.
class LifeFreedoms : public testing::TestWithParam<
                         std::tuple<std::uint64_t, std::pair<std::uint32_t, std::uint32_t>>> {};
INSTANTIATE_TEST_SUITE_P(Seeds, LifeFreedoms,
                         testing::Combine(testing::Range(std::uint64_t{0}, std::uint64_t{16}),
                                          testing::Values(std::pair{2U, 2U}, std::pair{2U, 3U},
                                                          std::pair{3U, 3U})));

TEST_P(LifeFreedoms, PassEveryCheck) {
    const auto& [seed, parts] = GetParam();
    const Habits habits{.defect = {}, .seed = seed, .part = parts.first, .card_part = parts.second};
    for (const nic::Profile profile : {nic::Profile::primary, nic::Profile::small}) {
        nic::checks::Invariants invariants{profile};
        RingPlay play{
            {.habits = habits, .options = {}, .profile = profile, .invariants = &invariants}};
        play.card().allow_slow_dma();
        AnyHost host{play, habits};
        play.interrupt([&host](const nic::Access& access, nic::Stimulus& card) {
            host.interrupt(access, card);
        });
        for (int round = 0; round < 4; ++round) {
            for (int step = 0; step < 60; ++step) {
                host.act();
                // Often within one pass, and now and then beyond a deadline.
                play.run_for(host.any(6) == 0 ? host.any(12'000'000) : host.any(3'000));
            }
            play.card().hold_old_generation(false);
            play.card().set_link(true, 10'000'000);
            play.interrupt(nullptr);
            host.calm();
            play.run_for(1 + host.any(30'000'000));
            play.restart_device();
            play.interrupt([&host](const nic::Access& access, nic::Stimulus& card) {
                host.interrupt(access, card);
            });
            play.run_for(200'000);
        }
        play.interrupt(nullptr);
        play.restart_device();
        play.run_for(100'000'000);
        play.card().expect_shutdown();
        EXPECT_EQ(play.card().unfinished(), "");
        EXPECT_EQ(lines_of(play.finish()), "");
        // What the explorer asks holds on every path.
        EXPECT_EQ(invariants.broken() ? to_string(*invariants.broken()) : "", "");
        EXPECT_TRUE(nic::checks::Invariants::is_as_wanted(play.card(), profile));
        EXPECT_FALSE(invariants.command_waits(play.card()));
        EXPECT_EQ(play.card().suite().idle_checks({CheckId::queue, CheckId::time, CheckId::drain}),
                  "");
    }
}

}  // namespace
}  // namespace rehearsal
