#include "host/explore/world.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

#include "host/explore/path.hpp"
#include "host/explore/plan.hpp"
#include "host/explore/tests/stand_in.hpp"
#include "host/random/tests/stand_in.hpp"

namespace nic::explore {
namespace {

using Kind = Event::Kind;

constexpr Event kSend{.kind = Kind::send, .queue = 1};

Step pass() { return {.pass = true, .choices = {}}; }
Step single(const Event& event) {
    return {.pass = false, .choices = {{.access = 0, .event = event}}};
}

/// A small system, right behind the start of the firmware.
class System {
  public:
    explicit System(std::string_view name)
        : plan_{*find_plan(name)}, world_{plan_, stand_in(random::Flaw::none)} {}

    void do_step(const Step& step) {
        const World::Result result = world_.run(step);
        EXPECT_EQ(result.broken.value_or(""), "");
        world_.settle_words();
    }
    void rest() {
        while (world_.pass_is_due()) {
            do_step(pass());
        }
    }
    /// The sweeps force what sticks.
    void expire_all() {
        for (const Event& event : world_.events()) {
            if (event.kind == Kind::deadline) {
                do_step(single(event));
            }
        }
    }
    [[nodiscard]] Event change(HostChange::Kind kind) const {
        const auto found = std::ranges::find(plan_.changes, kind, &HostChange::kind);
        return {.kind = Kind::change,
                .queue = Event::kWholeCard,
                .what = static_cast<std::uint8_t>(found - plan_.changes.begin())};
    }

    [[nodiscard]] World& world() { return world_; }

  private:
    const Plan& plan_;
    World world_;
};

/// The card gives the chains back that it had fetched. Nobody may take them for chains of the
/// new rings.
TEST(Reset, LeavesNothingOfTheOldRings) {
    System system{"E2-sent"};
    World& world = system.world();
    system.rest();
    for (int frame = 0; frame < 2; ++frame) {
        system.do_step(single(kSend));
        system.rest();
    }
    const Event start = system.change(HostChange::Kind::start);
    system.do_step(single(system.change(HostChange::Kind::reset)));
    std::size_t starts = 0;
    for (int step = 0; step < 100 && starts == 0; ++step) {
        if (!world.pass_is_due()) {
            system.expire_all();
            continue;
        }
        const auto before = world.save();
        const World::Result all = world.run(pass(), true);
        for (const Choice& choice : all.openings) {
            if (choice.event == start) {
                ++starts;
                world.restore(*before);
                system.do_step({.pass = true, .choices = {choice}});
                system.rest();
                EXPECT_TRUE(std::ranges::contains(world.events(), kSend)) << choice.access;
            }
        }
        world.restore(*before);
        system.do_step(pass());
    }
    EXPECT_GT(starts, 0U);
}

/// Right behind a frame the card has not taken it yet, and one access later it has fetched the
/// chain. A reset finds two different states there. Between two passes that follow each other
/// at once it finds only the first, so the frame has to come inside the pass.
TEST(Reset, IsTriedBeforeAndAfterTheCardTakesAFrame) {
    System system{"E2-command"};
    World& world = system.world();
    const Event reset = system.change(HostChange::Kind::reset);
    std::size_t frames = 0;
    while (world.pass_is_due() && frames == 0) {
        const auto before = world.save();
        for (const Choice& frame : world.run(pass()).openings) {
            if (frame.event.kind == Kind::frame) {
                ++frames;
                world.restore(*before);
                const auto behind = world.run({.pass = true, .choices = {frame}}).openings;
                const auto next = static_cast<std::uint16_t>(frame.access + 1);
                EXPECT_TRUE(std::ranges::contains(behind, Choice{frame.access, reset}));
                EXPECT_TRUE(std::ranges::contains(behind, Choice{next, reset}));
            }
        }
        world.restore(*before);
        system.do_step(pass());
    }
    EXPECT_GT(frames, 0U);
}

}  // namespace
}  // namespace nic::explore
