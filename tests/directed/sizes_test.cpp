#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

#include "bench.hpp"
#include "host/checks/journal.hpp"
#include "host/checks/spec.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"

// W-CPU-20: the sizes in HW_CAPS at a start.
namespace directed {
namespace {

namespace spec = nic::checks::spec;
using Values = std::vector<std::uint32_t>;

class W_CPU_20 : public Row, public testing::WithParamInterface<std::uint32_t> {
  protected:
    static nic::PowerOn sizes() {
        nic::PowerOn options;
        options.hw_caps = GetParam();
        return options;
    }
    static Values writes(const nic::checks::PassRecord& pass) {
        Values addresses;
        for (const auto& access : pass.accesses) {
            if (access.write) {
                addresses.push_back(access.address);
            }
        }
        return addresses;
    }
};

class W_CPU_20_Refused : public W_CPU_20 {};
INSTANTIATE_TEST_SUITE_P(Sizes, W_CPU_20_Refused,
                         testing::Values(0x20100100, 0x20100105, 0x20110104, 0x21100104, 0x20100184,
                                         0x20900104, 0xA0100104));

TEST_P(W_CPU_20_Refused, FeedsOnly) {
    Bench bench{sizes()};
    for (int call = 0; call < 20; ++call) {
        bench.machine().run_pass();
    }
    trigger(bench.journal().starts().size() == 1, "a start with sizes without room");
    EXPECT_EQ(writes(bench.start().sequence), (Values{spec::reg(REG_FW_STATE)}));
    EXPECT_EQ(bench.value(spec::reg(REG_FW_STATE)), 2U);
    EXPECT_FALSE(bench.start().passes.empty());
    for (const auto& pass : bench.start().passes) {
        for (const std::uint32_t address : writes(pass)) {
            EXPECT_EQ(address, spec::reg(REG_WDOG_FEED));
        }
    }
    bench.finish({nic::checks::CheckId::harness, nic::checks::CheckId::registers});
}

class W_CPU_20_Accepted : public W_CPU_20 {};
INSTANTIATE_TEST_SUITE_P(Sizes, W_CPU_20_Accepted, testing::Values(0x20100104, 0x1F0F0104));

TEST_P(W_CPU_20_Accepted, NeighborStarts) {
    Bench bench{sizes()};
    bench.clear_start();
    trigger(bench.journal().starts().size() == 1, "a start with sizes that fit");
    EXPECT_EQ(bench.value(spec::reg(REG_FW_STATE)), 1U);
    bench.finish();
}

}  // namespace
}  // namespace directed
