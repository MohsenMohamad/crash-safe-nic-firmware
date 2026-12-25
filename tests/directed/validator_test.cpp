#include <gtest/gtest.h>

#include <cstdint>

#include "bench.hpp"
#include "driver.hpp"
#include "interface/firmware_units.h"
#include "traffic.hpp"

// W-CTL-22 without MQ. No driver can get there with a command (HIF-03).
namespace directed {
namespace {

std::uint32_t validate(std::uint64_t features) {
    const Bytes command = set_pairs(2);
    return ctrl_validate(command.data(), static_cast<std::uint32_t>(command.size()), false,
                         features, 4);
}

class W_CTL_22_Unit : public Row {};

TEST_F(W_CTL_22_Unit, PairsWithoutMq) {
    EXPECT_EQ(validate(without_feature(22)), kErr);
    trigger(true, "VQ_PAIRS_SET without bit 22");
}

TEST_F(W_CTL_22_Unit, NeighborPairsWithMq) {
    EXPECT_EQ(validate(kAllFeatures), kOk);
    trigger(true, "VQ_PAIRS_SET with bit 22");
}

}  // namespace
}  // namespace directed
