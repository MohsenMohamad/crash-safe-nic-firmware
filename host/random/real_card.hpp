#pragma once

#include <algorithm>
#include <cstdint>

namespace nic::random {

/// The stage that the real card is complete for: the lowest NIC_STAGE of its three targets.
inline constexpr int kCardStage = std::min({FIRMWARE_STAGE, MODEL_STAGE, MACHINE_STAGE});
/// The settings and their checks are of stage 2.
inline constexpr bool kCardIsThere = kCardStage >= 2;
/// The last part of stage 3 that all three have: the lowest NIC_PART, 0 without it.
inline constexpr int kCardPart = std::min({FIRMWARE_PART, MODEL_PART, MACHINE_PART});
/// Queues that stop, reset and recover come with part 2. NIC_PART goes away with stage 3.
inline constexpr bool kCardHasQueues = kCardStage >= 3 || kCardPart >= 2;
/// The part of the device model alone, for checks::Judgement.
inline constexpr std::uint32_t kPartWithoutFirmware = std::min({MODEL_PART, MACHINE_PART});

}  // namespace nic::random
