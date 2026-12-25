#pragma once

#include <algorithm>

namespace nic::random {

/// The stage that the real card is complete for: the lowest NIC_STAGE of its three targets.
inline constexpr int kCardStage = std::min({FIRMWARE_STAGE, MODEL_STAGE, MACHINE_STAGE});
/// The settings and their checks are of stage 2.
inline constexpr bool kCardIsThere = kCardStage >= 2;

}  // namespace nic::random
