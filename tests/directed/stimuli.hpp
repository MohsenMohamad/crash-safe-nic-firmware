#pragma once

#include <array>
#include <cstdint>

#include "host/checks/spec.hpp"
#include "interface/registers.h"

/// The changes of level of docs/verification/stage-1.md as data. The rows use them on
/// the device, and tests/checks holds them against docs/spec without one.
namespace directed {

inline constexpr std::uint32_t kMisuse = 1;
inline constexpr std::uint64_t kAllFeatures =
    (std::uint64_t{nic::checks::spec::kFeaturesHigh} << 32U) | nic::checks::spec::kFeaturesLow;
inline constexpr std::array<std::uint8_t, 2> kUnknownCommand = {0xFF, 0xFF};
/// A header of zeros. Its length is right and its `crc` is not.
inline constexpr std::array<std::uint8_t, 20> kDamagedRequest = {};

/// The register that `Bench::change` changes, and its new value.
struct Change {
    std::uint32_t address = 0;
    std::uint32_t value = 0;
};

[[nodiscard]] constexpr Change change_of(std::uint32_t event) {
    namespace spec = nic::checks::spec;
    switch (event) {
        case EVENT_FATAL:
            return {.address = spec::reg(REG_ERR_STICKY), .value = 1};
        case EVENT_HOST:
            return {.address = spec::reg(REG_HOST_STATE), .value = 2};
        case EVENT_QUEUE:
            return {.address = spec::queue_reg(0, REG_Q_HOST), .value = 1};
        case EVENT_CTRL:
            return {.address = spec::reg(REG_CC_STATE), .value = 0x00020001};
        case EVENT_TABLE:
            return {.address = spec::reg(REG_TBL_OLDEST), .value = 0xFFFFFFFF};
        case EVENT_MBOX:
            return {.address = spec::reg(REG_MB_STATE), .value = 0x00140001};
        case EVENT_LINK:
            return {.address = spec::reg(REG_LINK_STATE), .value = 0};
        default:
            return {};
    }
}

}  // namespace directed
