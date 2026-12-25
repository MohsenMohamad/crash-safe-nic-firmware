#include "host/checks/limits.hpp"

#include <cstdint>
#include <optional>
#include <string_view>

#include "host/checks/spec.hpp"
#include "interface/registers.h"

namespace nic::checks {
namespace {

constexpr std::uint32_t kFull = 1;
constexpr std::uint32_t kTruncated = 2;

constexpr std::uint32_t bytes_of(std::uint32_t slot) { return slot >> 16U; }
constexpr std::uint32_t flags_of(std::uint32_t slot) { return slot & 0xFFFFU; }

/// The size of an empty slot is not defined.
bool possible_command(std::uint32_t slot) {
    const std::uint32_t flags = flags_of(slot);
    if ((flags & kFull) == 0) {
        return flags == 0;
    }
    return flags <= (kFull | kTruncated) && kCommandBytes.allow(bytes_of(slot)) &&
           ((flags & kTruncated) == 0 || bytes_of(slot) == kCommandBytes.largest);
}

bool possible_request(std::uint32_t slot) {
    const std::uint32_t flags = flags_of(slot);
    return flags == 0 || (flags == kFull && kRequestBytes.allow(bytes_of(slot)));
}

std::optional<std::string_view> unless(bool possible, std::string_view values) {
    return possible ? std::nullopt : std::optional{values};
}

}  // namespace

bool may_negotiate(std::uint64_t features) {
    constexpr std::uint64_t kOffered =
        (std::uint64_t{spec::kFeaturesHigh} << 32U) | spec::kFeaturesLow;
    // CTRL_VQ, MQ and VERSION_1
    constexpr std::uint64_t kNeeded =
        (std::uint64_t{1} << 17U) | (std::uint64_t{1} << 22U) | (std::uint64_t{1} << 32U);
    return (features & ~kOffered) == 0 && (features & kNeeded) == kNeeded;
}

std::optional<std::string_view> possible_instead(std::uint32_t offset, std::uint32_t value,
                                                 const spec::Numbers& numbers) {
    switch (offset) {
        case REG_ERR_STICKY:
            // Bit 5 belongs to the update extension.
            return unless(value <= 0x3F, "bits 0 to 5");
        case REG_HOST_STATE:
            return unless(value <= 2, "0, RESET_REQ or DRIVER_OK, by DEV-02 not both");
        case REG_FEAT_DRIVER_LOW:
            return unless((value & ~spec::kFeaturesLow) == 0, "offered features");
        case REG_FEAT_DRIVER_HIGH:
            return unless((value & ~spec::kFeaturesHigh) == 0, "offered features");
        case REG_LINK_STATE:
            return unless(value <= 1, "0 or 1");
        case REG_LINK_RATE:
            return unless(value >= kLowestRateKbit, "1,000,000 kbit/s or more");
        case REG_CC_STATE:
            return unless(possible_command(value), "empty, or 2 to 4,096 bytes");
        case REG_MB_STATE:
            return unless(possible_request(value), "empty, or 20 to 256 bytes");
        default:
            break;
    }
    if (offset >= REG_QUEUE_BASE &&
        offset < REG_QUEUE_BASE + (numbers.queues() * REG_QUEUE_STRIDE)) {
        switch ((offset - REG_QUEUE_BASE) % REG_QUEUE_STRIDE) {
            case REG_Q_STATE:
                return unless(value <= 5, "0 to 5");
            case REG_Q_HOST:
                return unless(value <= 1, "0 or 1");
            default:
                break;
        }
    }
    return std::nullopt;
}

}  // namespace nic::checks
