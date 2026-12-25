#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <string_view>

#include "generator.hpp"
#include "host/checks/check.hpp"
#include "host/checks/spec.hpp"
#include "interface/registers.h"
#include "script.hpp"
#include "steps.hpp"

// CHK-HOST: what the host sees, the features and the link.
namespace {

namespace spec = nic::checks::spec;
using nic::checks::CheckId;
using script::expect_fail;
using script::expect_pass;
using script::first_pass;
using script::Generator;
using script::Script;
using script::start_steps;
using script::started;
using script::write_to;

void fails(Script& s, std::string_view rule, std::uint64_t entry) {
    s.close();
    expect_fail(s, CheckId::host, rule, entry);
}

TEST(Features, AreTheOnesOfTheSpecification) {
    // cpu_start is entry 0, FEAT_OFFER are steps 10 and 11.
    for (std::uint32_t bit = 0; bit < 32; ++bit) {
        auto low = start_steps();
        write_to(low, spec::reg(REG_FEAT_OFFER_LOW))->value ^= 1U << bit;
        Script one = started(low);
        first_pass(one);
        fails(one, "HIF-01", 11);

        auto high = start_steps();
        write_to(high, spec::reg(REG_FEAT_OFFER_HIGH))->value ^= 1U << bit;
        Script other = started(high);
        first_pass(other);
        fails(other, "HIF-01", 12);
    }
}

/// F-106.
TEST(Features, AreOfferedBeforeFwState) {
    auto steps = start_steps();
    std::rotate(write_to(steps, spec::reg(REG_FEAT_OFFER_LOW)), std::prev(steps.end()),
                steps.end());
    Script early = started(steps);
    first_pass(early);
    fails(early, "HIF-01", 11);

    for (const std::uint32_t word : {REG_FEAT_OFFER_LOW, REG_FEAT_OFFER_HIGH}) {
        steps = start_steps();
        steps.erase(write_to(steps, spec::reg(word)));
        Script half = started(steps);
        first_pass(half);
        fails(half, "HIF-01", 14);
    }
}

/// Run 9 serves LINK after the link went down, up to the reads.
Script link_down() {
    Generator g;
    g.clear_start();
    g.change_link(false);
    Script s = g.record();
    s.wake(0x80);
    s.clear(EVENT_LINK);
    s.read(REG_LINK_STATE, 0);
    s.read(REG_LINK_RATE, 10'000'000);
    return s;
}

TEST(HostStatus, FollowsTheLink) {
    Script right = link_down();
    right.write(REG_HOST_STATUS, 0);
    script::trace_event(right, EVENT_LINK);
    right.end_pass();
    right.close();
    expect_pass(right);

    Script stale = link_down();
    script::trace_event(stale, EVENT_LINK);
    const std::uint64_t end = stale.end_pass();
    fails(stale, "LNK-01", end);

    // The value before, and the present one with a bit that does not belong to it.
    for (const std::uint32_t wrong : {1U, 2U}) {
        Script s = link_down();
        const std::uint64_t bad = s.write(REG_HOST_STATUS, wrong);
        script::trace_event(s, EVENT_LINK);
        s.end_pass();
        fails(s, "LNK-01", bad);
    }
}

TEST(HostStatus, IsNotWrittenBeforeTheLinkIsKnown) {
    auto steps = start_steps();
    steps.push_back({.address = spec::reg(REG_HOST_STATUS), .value = 1, .write = true});
    Script s = started(steps);
    const std::uint64_t bad = s.next_number() - 1;
    first_pass(s);
    fails(s, "LNK-01", bad);
}

/// The link changes after the read. The event comes again, so the old value may stand
/// until the next pass.
TEST(HostStatus, MayBeOneChangeBehind) {
    Generator g;
    g.clear_start();
    bool flip = true;
    g.before_access = [&](std::uint32_t address, bool write) {
        if (flip && write && address == spec::reg(REG_HOST_STATUS)) {
            flip = false;
            g.change_link(true);
        }
    };
    g.change_link(false);
    g.settle();
    EXPECT_FALSE(flip);
    g.record().close();
    expect_pass(g.record());
}

}  // namespace
