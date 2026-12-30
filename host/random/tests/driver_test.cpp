#include "host/random/driver.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <format>
#include <ostream>
#include <span>
#include <string>
#include <vector>

#include "host/checks/spec.hpp"
#include "host/random/operation.hpp"
#include "host/reference/ring.hpp"
#include "interface/testbench.hpp"

namespace nic::random {
namespace {

using reference::Cause;

checks::spec::Numbers small_card() { return checks::spec::numbers(Profile::small); }
constexpr std::uint32_t kReceive = 0;
constexpr std::uint32_t kTransmit = 3;
constexpr std::uint32_t kControl = 4;

Piece readable(std::uint32_t size) { return {.size = size, .writable = false}; }
Piece writable(std::uint32_t size) { return {.size = size, .writable = true}; }

/// One queue of a driver, and what the reference model finds in its ring.
class Ring {
  public:
    Ring(std::uint32_t queue, const RingPlan& plan)
        : queue_{queue}, plan_{plan}, driver_{small_card(), plan}, regions_{driver_.new_rings()} {
        setup_ = driver_.start(queue);
    }

    [[nodiscard]] Driver& driver() { return driver_; }
    [[nodiscard]] const RingSetup& setup() const { return setup_; }
    [[nodiscard]] reference::Memory memory() const {
        std::vector<reference::Region> regions;
        regions.reserve(regions_.size());
        for (const GuestRegion& region : regions_) {
            regions.push_back({.address = region.address, .bytes = region.bytes});
        }
        return reference::Memory{regions};
    }
    [[nodiscard]] reference::Look look(std::uint32_t index) const {
        return reference::look_at(memory(),
                                  {.descriptors = setup_.descriptors,
                                   .available = setup_.available,
                                   .used = setup_.used,
                                   .size = setup_.size},
                                  reference::direction_of(queue_, small_card().pairs),
                                  static_cast<std::uint16_t>(plan_.base + index));
    }
    [[nodiscard]] std::uint16_t head(std::uint32_t index) const {
        const auto found = look(index);
        return found.chain ? found.chain->head : std::uint16_t{0xFFFF};
    }
    /// What a device does: writes the element, and then the index.
    void give_back(std::uint32_t index, std::uint16_t head) {
        const auto at = static_cast<std::uint16_t>(plan_.base + index);
        store(setup_.used + 4 + (std::uint64_t{8} * (at % setup_.size)), head);
        store(setup_.used + 2, static_cast<std::uint16_t>(at + 1));
    }

  private:
    void store(std::uint64_t address, std::uint16_t value) {
        const std::span<std::byte> bytes =
            regions_.front().bytes.subspan(address - regions_.front().address, 2);
        bytes[0] = static_cast<std::byte>(value & 0xFFU);
        bytes[1] = static_cast<std::byte>(value >> 8U);
    }

    std::uint32_t queue_;
    RingPlan plan_;
    Driver driver_;
    std::vector<GuestRegion> regions_;
    RingSetup setup_;
};

TEST(Driver, OffersWhatWasAskedAcrossTheWrapOfTheIndex) {
    Ring ring{kControl, {.entries = 4, .base = 0xFFFF}};
    const OfferChains chains{
        .queue = kControl, .copies = 3, .pieces = {readable(3), writable(1)}, .bytes = {4, 0, 2}};
    // Four descriptors are enough for two of them.
    EXPECT_TRUE(ring.driver().offer(chains));
    EXPECT_EQ(ring.driver().offered(kControl), 1);
    for (const std::uint32_t index : {0U, 1U}) {
        const auto found = ring.look(index);
        ASSERT_TRUE(found.chain.has_value());
        const reference::Chain chain = found.chain.value_or(reference::Chain{});
        EXPECT_EQ(chain.writable_bytes(), 1);
        EXPECT_EQ(reference::gather(ring.memory(), chain, 0, 10), (ByteString{4, 0, 2}));
    }
    EXPECT_FALSE(ring.look(2).chain.has_value());
    EXPECT_EQ(ring.look(2).cause, Cause::none);
}

TEST(Driver, OffersADescriptorAgainOnlyAfterItCameBack) {
    Ring ring{kReceive, {.entries = 4, .base = 0xFFFE}};
    const OfferChains one{.queue = kReceive, .pieces = {writable(100)}, .bytes = {}};
    for (int i = 0; i < 4; ++i) {
        EXPECT_TRUE(ring.driver().offer(one));
    }
    EXPECT_FALSE(ring.driver().offer(one));
    // The used ring decides, not the order of the offers.
    const std::uint16_t third = ring.head(2);
    ring.give_back(0, third);
    EXPECT_TRUE(ring.driver().offer(one));
    EXPECT_EQ(ring.head(4), third);
    EXPECT_FALSE(ring.driver().offer(one));
    // An element that names no chain gives nothing back.
    ring.give_back(1, 0x7777);
    EXPECT_FALSE(ring.driver().offer(one));
}

TEST(Driver, StartsAgainWithEmptyRingsBesideTheOldOnes) {
    Driver driver{small_card(), {.entries = 8, .base = 5}};
    const auto before = driver.new_rings();
    const RingSetup setup = driver.start(kReceive);
    EXPECT_TRUE(driver.offer({.queue = kReceive, .pieces = {writable(100)}, .bytes = {}}));
    const auto index = [&](const std::vector<GuestRegion>& regions) {
        return regions.front().bytes[setup.available - regions.front().address + 2];
    };
    EXPECT_EQ(index(before), std::byte{6});
    const auto after = driver.new_rings();
    (void)driver.start(kReceive);
    EXPECT_EQ(index(after), std::byte{5});
    EXPECT_EQ(index(before), std::byte{6});
    EXPECT_EQ(before.front().address, after.front().address);
}

TEST(Driver, SetsAndClearsTheFlag) {
    Ring ring{kReceive, {.entries = 8}};
    ring.driver().set_quiet(kReceive, true);
    EXPECT_EQ(ring.memory().load16(ring.setup().available), 1);
    ring.driver().set_quiet(kReceive, false);
    EXPECT_EQ(ring.memory().load16(ring.setup().available), 0);
}

struct Damage {
    std::uint32_t queue = 0;
    Cause cause = Cause::none;
};
void PrintTo(const Damage& damage, std::ostream* out) {
    *out << "queue_" << damage.queue << "_cause_" << static_cast<int>(damage.cause);
}

std::vector<Damage> damages() {
    std::vector<Damage> all;
    for (const std::uint32_t queue : {kReceive, kTransmit, kControl}) {
        for (std::uint32_t cause = 1; cause <= kLastCause; ++cause) {
            all.push_back({.queue = queue, .cause = static_cast<Cause>(cause)});
        }
    }
    return all;
}

class DamagedRing : public testing::TestWithParam<Damage> {
  protected:
    static OfferChains chains() {
        OfferChains result{.queue = GetParam().queue, .pieces = {}, .bytes = {}};
        if (GetParam().queue != kReceive) {
            result.pieces = {readable(12), readable(30)};
        }
        if (GetParam().queue != kTransmit) {
            result.pieces.push_back(writable(20));
        }
        return result;
    }
};
INSTANTIATE_TEST_SUITE_P(Each, DamagedRing, testing::ValuesIn(damages()),
                         testing::PrintToStringParamName());

TEST_P(DamagedRing, HasThisFaultFirstAndIsRepaired) {
    const std::uint32_t queue = GetParam().queue;
    // Every form of the damage. Most of them need few bits, a size needs 24 values.
    for (std::uint32_t variant = 0; variant < 48; ++variant) {
        const std::string trace = std::format("variant {}", variant);
        Ring ring{queue, {.entries = 8, .base = 0xFFFF}};
        OfferChains bad = chains();
        bad.cause = static_cast<std::uint32_t>(GetParam().cause);
        bad.variant = variant;
        ASSERT_TRUE(ring.driver().offer(chains())) << trace;
        ASSERT_FALSE(ring.driver().is_damaged(queue)) << trace;
        ASSERT_TRUE(ring.driver().offer(bad)) << trace;
        ASSERT_TRUE(ring.driver().is_damaged(queue)) << trace;

        ASSERT_EQ(ring.look(1).cause, GetParam().cause) << trace;
        // Only a wrong index is seen in front of the chain before.
        const bool at_once = GetParam().cause == Cause::pending_count;
        ASSERT_EQ(ring.look(0).cause, at_once ? Cause::pending_count : Cause::none) << trace;
        // A broken ring gets nothing more.
        ASSERT_FALSE(ring.driver().offer(chains())) << trace;

        ring.driver().repair(queue);
        ASSERT_FALSE(ring.driver().is_damaged(queue)) << trace;
        const auto found = ring.look(1);
        ASSERT_EQ(found.cause, Cause::none) << trace;
        ASSERT_TRUE(found.chain.has_value()) << trace;
        const reference::Chain chain = found.chain.value_or(reference::Chain{});
        ASSERT_EQ(chain.readable_bytes(), queue == kReceive ? 0 : 42) << trace;
        ASSERT_EQ(chain.writable_bytes(), queue == kTransmit ? 0 : 20) << trace;
        ASSERT_FALSE(ring.look(2).chain.has_value()) << trace;
    }
}

TEST(IsLegal, FollowsTheRulesOfEachQueue) {
    const auto legal = [](std::uint32_t queue, std::vector<Piece> pieces, ByteString bytes = {}) {
        return is_legal({.queue = queue, .pieces = std::move(pieces), .bytes = std::move(bytes)},
                        small_card());
    };
    EXPECT_TRUE(legal(kReceive, {writable(1)}));
    EXPECT_FALSE(legal(kReceive, {writable(0)}));
    EXPECT_FALSE(legal(kReceive, {readable(1)}));
    EXPECT_TRUE(legal(kTransmit, {readable(12)}));
    EXPECT_FALSE(legal(kTransmit, {readable(11)}));
    EXPECT_TRUE(legal(kControl, {readable(2), writable(1)}, {1, 2}));
    EXPECT_FALSE(legal(kControl, {readable(2), writable(1)}, {1, 2, 3}));
    EXPECT_FALSE(legal(kControl, {readable(1), writable(1)}));
    EXPECT_FALSE(legal(kControl, {readable(2)}));
    EXPECT_FALSE(legal(kControl, {writable(1), readable(2)}));
    EXPECT_FALSE(legal(kControl + 1, {writable(1)}));
    EXPECT_FALSE(legal(kReceive, {}));
    EXPECT_TRUE(legal(kReceive, {writable(kBufferBytes)}));
    EXPECT_FALSE(legal(kReceive, {writable(kBufferBytes + 1)}));
    EXPECT_TRUE(legal(kReceive, std::vector<Piece>(kMostPieces, writable(1))));
    EXPECT_FALSE(legal(kReceive, std::vector<Piece>(kMostPieces + 1, writable(1))));
}

/// 1 us at least, and at most the longest time of the profile.
TEST(Latencies, BelongToTheChainAndTheStep) {
    Latencies first{Profile::small, 7};
    Latencies second{Profile::small, 7};
    bool any_other = false;
    for (std::uint64_t chain = 0; chain < 200; ++chain) {
        for (const DmaStep step : {DmaStep::data, DmaStep::index}) {
            const std::uint64_t latency = first.latency_ns(0, chain, step);
            ASSERT_GE(latency, 1'000);
            ASSERT_LE(latency, 4'000);
            any_other = any_other || latency != DmaTiming::DEFAULT_NS;
            // Whatever was asked before.
            ASSERT_EQ(second.latency_ns(3, chain, step), latency);
        }
    }
    EXPECT_TRUE(any_other);
}

TEST(Latencies, KeepOneOperationStuckAtATime) {
    Latencies latencies{Profile::small, 0};
    latencies.stick({5, DmaStep::index});
    latencies.stick({6, DmaStep::data});
    EXPECT_EQ(latencies.latency_ns(0, 5, DmaStep::data), DmaTiming::DEFAULT_NS);
    EXPECT_EQ(latencies.latency_ns(0, 5, DmaStep::index), DmaTiming::STUCK);
    EXPECT_EQ(latencies.latency_ns(0, 6, DmaStep::data), DmaTiming::DEFAULT_NS);
    latencies.observe({.address = 0,
                       .value = static_cast<std::uint32_t>(DmaStep::index) | NO_EFFECT,
                       .kind = Observed::dma_end,
                       .guest = 5});
    EXPECT_FALSE(latencies.stuck().has_value());
    EXPECT_EQ(latencies.latency_ns(0, 6, DmaStep::data), DmaTiming::STUCK);
    latencies.stick({7, DmaStep::data});
    latencies.stick_no_more();
    EXPECT_EQ(latencies.latency_ns(0, 7, DmaStep::data), DmaTiming::DEFAULT_NS);
}

}  // namespace
}  // namespace nic::random
