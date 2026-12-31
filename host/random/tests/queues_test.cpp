#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <ostream>
#include <string>
#include <utility>
#include <vector>

#include "host/checks/spec.hpp"
#include "host/random/operation.hpp"
#include "host/random/player.hpp"
#include "host/random/tests/flaws.hpp"
#include "host/random/tests/printing.hpp"
#include "host/reference/ring.hpp"
#include "interface/observation.hpp"
#include "interface/testbench.hpp"

/// The operations of a card with queues: a correct card passes them, and the checks notice a
/// wrong one.
namespace nic::random {
namespace {

constexpr std::uint64_t kFeatures = 0x1020'0001'00CF'0020;
constexpr std::uint32_t kControl = 4;  ///< Of the small profile.

Operation then(Action action, std::uint64_t run_ns = 0) {
    return {.id = 0, .action = std::move(action), .place = {}, .run_ns = run_ns};
}

/// A frame for every filter: broadcast, without a VLAN tag.
Operation broadcast(std::uint64_t run_ns = 0) {
    ByteString bytes(60, 0);
    std::fill_n(bytes.begin(), 6, std::uint8_t{0xFF});
    return then(SendFrame{.bytes = std::move(bytes), .delay_ns = 0, .classify_ns = 0}, run_ns);
}

OfferChains buffers(std::uint32_t copies) {
    return {
        .queue = 0, .copies = copies, .pieces = {{.size = 1'600, .writable = true}}, .bytes = {}};
}
OfferChains frames(std::uint32_t copies, std::uint32_t size = 100) {
    return {.queue = 1,
            .copies = copies,
            .pieces = {{.size = 12, .writable = false}, {.size = size, .writable = false}},
            .bytes = {}};
}
OfferChains command(ByteString bytes) {
    const auto size = static_cast<std::uint32_t>(bytes.size());
    return {.queue = kControl,
            .pieces = {{.size = size, .writable = false}, {.size = 1, .writable = true}},
            .bytes = std::move(bytes)};
}
OfferChains damaged(OfferChains chains, std::uint32_t cause) {
    chains.cause = cause;
    return chains;
}

struct Case {
    std::string name;
    std::vector<Operation> operations;
    Flaw flaw = Flaw::none;
    std::string rule;  ///< That the wrong card breaks.
    /// What the correct card has done by then.
    std::optional<std::string> seen = std::nullopt;
    RingPlan rings{.entries = 8, .base = 0, .latencies = 0};
    Scope scope = Scope::queues;
};
void PrintTo(const Case& value, std::ostream* out) { *out << value.name; }

std::vector<Case> cases() {
    constexpr std::uint64_t kUs = 1'000;
    constexpr std::uint64_t kMs = 1'000'000;
    const Operation settle = then(Wait{}, 100 * kUs);
    // The first chain of the episode never ends by itself.
    const Operation stuck = then(Stick{.chain = 0, .step = DmaStep::data});
    return {
        {.name = "receive_buffers",
         .operations = {then(buffers(2)), broadcast(20 * kUs), broadcast(20 * kUs)},
         .flaw = Flaw::short_length,
         .rule = "RNG-04"},
        {.name = "transmit_frames",
         .operations = {settle, then(frames(3), 100 * kUs)},
         .flaw = Flaw::lost_doorbell,
         .rule = "DEV-11"},
        {.name = "command_across_the_wrap",
         .operations = {settle, then(command({4, 0, 1, 0}), 50 * kUs), then(command({4, 0, 2, 0}))},
         .flaw = Flaw::unwrapped_index,
         .rule = "DEV-11",
         .rings = {.entries = 4, .base = 0xFFFF, .latencies = 0}},
        {.name = "latencies",
         .operations = {settle, then(command({4, 0, 1, 0}), 50 * kUs), then(frames(2))},
         .flaw = Flaw::fixed_latency,
         .rule = "DEV-10",
         .rings = {.entries = 8, .base = 0, .latencies = 1}},
        {.name = "damaged_ring",
         .operations = {settle, then(damaged(buffers(1), 5)), broadcast(50 * kUs)},
         .flaw = Flaw::accepted_indirect,
         .rule = "RNG-14",
         .seen = "X-08 indirect, RX, none in flight"},
        {.name = "quiet",
         .operations = {then(buffers(2)), then(SetQuiet{.queue = 0, .on = true}),
                        broadcast(50 * kUs), broadcast(50 * kUs)},
         .flaw = Flaw::loud,
         .rule = "RNG-03"},
        {.name = "disable",
         .operations = {settle, then(SetEnable{.queue = 1, .on = false}, 50 * kUs)},
         .flaw = Flaw::forgotten_stop,
         .rule = "QRC-01",
         .seen = "X-04 RUN, stop, TX"},
        {.name = "reset",
         .operations = {settle, then(command({4, 0, 1, 0}), 50 * kUs), then(RequestReset{}),
                        then(BringUp{.features = kFeatures})},
         .flaw = Flaw::kept_settings,
         .rule = "HRS-01",
         .seen = "X-04 RUN, reset, control"},
        {.name = "link_change_in_a_reset",
         .operations = {settle, then(RequestReset{}, 2 * kUs),
                        then(SetLink{.up = false, .rate_kbit = 0}, 50 * kUs),
                        then(BringUp{.features = kFeatures})},
         .flaw = Flaw::silent_link,
         .rule = "HIF-04"},
        {.name = "stuck_operation",
         .operations = {settle, stuck, then(buffers(1)), broadcast(50 * kUs),
                        then(SetEnable{.queue = 0, .on = false}, 60 * kMs)},
         .flaw = Flaw::no_force,
         .rule = "LOP-05",
         .seen = "X-05 ABORTING, FORCE"},
        {.name = "late_end_of_a_stuck_operation",
         .operations = {settle, stuck, then(buffers(1)), broadcast(50 * kUs),
                        then(SetEnable{.queue = 0, .on = false}, 60 * kMs),
                        then(FinishDma{.chain = 0, .step = DmaStep::data}, 10 * kUs)},
         .flaw = Flaw::late_write,
         .rule = "DEV-12",
         .seen = "X-05 ABORTING, FORCE"},
        {.name = "recovery",
         .operations = {settle, stuck, then(buffers(3)), broadcast(), broadcast(), broadcast(),
                        then(Wait{}, 100 * kMs), broadcast(50 * kUs)},
         .flaw = Flaw::lost_chains,
         .rule = "VHU-04",
         .seen = "X-04 STOPPING, DMA stuck, RX"},
    };
}

/// COAL_TX_SET with these values.
Operation coalesce(std::uint8_t packets, std::uint8_t usecs) {
    return then(command({6, 0, packets, 0, 0, 0, usecs, 0, 0, 0}), 50'000);
}

/// COA-01 to COA-05.
std::vector<Case> coalescing_cases() {
    constexpr std::uint64_t kUs = 1'000;
    const Operation settle = then(Wait{}, 100 * kUs);
    const auto expire = [](std::uint64_t run_ns) {
        return then(ExpireCoalescing{.queue = 1}, run_ns);
    };
    // From the doorbell to the used index: twice 1 us, and in between the wire.
    const std::uint64_t used_ns =
        (2 * kUs) + reference::wire_ns(100, checks::spec::numbers(Profile::small).link_rate_kbit);
    std::vector<Case> cases = {
        {.name = "last_chain_and_time_at_once",
         .operations = {settle, coalesce(2, 200), then(frames(1), 10 * kUs),
                        then(frames(1), used_ns), expire(10 * kUs)},
         .flaw = Flaw::hasty_timer,
         .rule = "BEH-01",
         .seen = "X-09 both at once, RUN"},
        {.name = "full_count",
         .operations = {settle, coalesce(2, 200), then(frames(2), 20 * kUs)},
         .flaw = Flaw::late_count,
         .rule = "COA-02",
         .seen = "X-09 count, RUN"},
        {.name = "expired_timer",
         .operations = {settle, coalesce(3, 200), then(frames(2), 20 * kUs), expire(kUs)},
         .flaw = Flaw::silent_timer,
         .rule = "COA-02",
         .seen = "X-09 timer, RUN"},
        {.name = "new_setting",
         .operations = {settle, coalesce(3, 200), then(frames(2), 20 * kUs), coalesce(0, 0)},
         .flaw = Flaw::stale_setting,
         .rule = "COA-03"},
        {.name = "waiting_at_halted",
         .operations = {settle, coalesce(3, 200), then(frames(2), 20 * kUs),
                        then(SetEnable{.queue = 1, .on = false}, 20 * kUs)},
         .flaw = Flaw::silent_halt,
         .rule = "COA-05"},
        {.name = "time_that_is_over_in_a_stop",
         .operations = {settle, coalesce(3, 30), then(Stick{.chain = 2, .step = DmaStep::index}),
                        then(frames(2), 20 * kUs),
                        then(SetEnable{.queue = 1, .on = false}, 60 * kUs)},
         .flaw = Flaw::restless_timer,
         .rule = "COA-05",
         .seen = "X-09 timer, STOPPING"},
    };
    for (Case& one : cases) {
        one.scope = Scope::coalescing;
    }
    return cases;
}

Card card(Flaw flaw, Scope scope = Scope::queues) {
    return {.profile = Profile::small, .make = with(flaw, scope), .scope = scope};
}
Played play_with(Flaw flaw, const Case& one) {
    return play(card(flaw, one.scope), {.beginning = {.features = kFeatures, .rings = one.rings},
                                        .operations = one.operations});
}

class QueueOperations : public testing::TestWithParam<Case> {};
INSTANTIATE_TEST_SUITE_P(Each, QueueOperations, testing::ValuesIn(cases()),
                         testing::PrintToStringParamName());
INSTANTIATE_TEST_SUITE_P(Coalescing, QueueOperations, testing::ValuesIn(coalescing_cases()),
                         testing::PrintToStringParamName());

TEST_P(QueueOperations, PassOnACorrectCard) {
    const Played played = play_with(Flaw::none, GetParam());
    EXPECT_EQ(played.state, State::pass) << played.reason;
    EXPECT_EQ(played.steps, GetParam().operations.size());
    if (const auto& bin = GetParam().seen) {
        ASSERT_TRUE(played.queue_bins.contains(*bin));
        EXPECT_GE(played.queue_bins.at(*bin), 1);
    }
}

TEST_P(QueueOperations, ShowAWrongCard) {
    const Played played = play_with(GetParam().flaw, GetParam());
    EXPECT_EQ(played.state, State::fail) << played.reason;
    EXPECT_EQ(played.failure.rule, GetParam().rule) << played.reason;
}

/// Operations stay legal when others are removed from an episode.
TEST(QueueOperation, DoNothingWhereADriverCannot) {
    const Case one{
        .name = "",
        .operations = {then(FinishDma{.chain = 7, .step = DmaStep::index}),
                       then(BringUp{.features = kFeatures}),
                       then(SetEnable{.queue = 2, .on = true}), then(RequestReset{}),
                       then(RequestReset{}), then(buffers(1)), then(BringUp{.features = kFeatures}),
                       then(damaged(command({4, 0, 1, 0}), 6), 50'000),
                       then(command({4, 0, 1, 0}), 50'000)},
        .rule = ""};
    const Played played = play_with(Flaw::none, one);
    EXPECT_EQ(played.state, State::pass) << played.reason;
    EXPECT_EQ(played.queue_activity.at(std::string{kResets}), 1);
    // The ring is broken, so the command behind the damage never comes.
    EXPECT_EQ(played.coverage.activity().at("accepted commands"), 0);
}

/// Stage 2 does not know them, and with queues a command is a chain.
TEST(QueueOperation, BelongToACardWithQueues) {
    EXPECT_TRUE(fits(OfferChains{}, Scope::queues));
    EXPECT_FALSE(fits(OfferChains{}, Scope::settings));
    EXPECT_TRUE(fits(FinishDma{}, Scope::queues));
    EXPECT_FALSE(fits(FinishDma{}, Scope::settings));
    EXPECT_TRUE(fits(SendCommand{}, Scope::settings));
    EXPECT_FALSE(fits(SendCommand{}, Scope::queues));
    EXPECT_TRUE(fits(Wait{}, Scope::queues));
    EXPECT_TRUE(fits(ExpireCoalescing{}, Scope::coalescing));
    EXPECT_FALSE(fits(ExpireCoalescing{}, Scope::queues));
    EXPECT_TRUE(fits(FinishDma{}, Scope::coalescing));
    EXPECT_FALSE(fits(SendCommand{}, Scope::coalescing));
    EXPECT_TRUE(fits(Wait{}, Scope::settings));
}

}  // namespace
}  // namespace nic::random
