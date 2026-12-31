#include "host/explore/relevant.hpp"

#include <cstdint>
#include <utility>

#include "host/checks/spec.hpp"
#include "host/explore/path.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/settings.h"
#include "interface/testbench.hpp"

namespace nic::explore {
namespace {

namespace spec = checks::spec;
using Kind = Event::Kind;

constexpr std::uint32_t kCommit = 2;

bool inside(std::uint32_t address, std::uint32_t base, std::uint32_t size) {
    return address - base < size;
}

/// What a COMMIT gives new settings: a frame that arrives, and the chains that wait for a
/// notification.
bool meets_settings(const Event& event) {
    return event.kind == Kind::frame || event.kind == Kind::coalescing ||
           (event.kind == Kind::finish && event.what == std::to_underlying(DmaStep::index));
}

bool depends_on_queue(std::uint32_t offset, const Access& access, std::uint32_t raised) {
    switch (offset) {
        case REG_Q_STATE:
        case REG_Q_HOST:
            return (raised & spec::bit(EVENT_QUEUE)) != 0;
        case REG_Q_AGE_US:
            // The firmware asks only whether an operation sticks. An event ends one or does
            // nothing to them.
            return access.value > kStuckUs;
        default:
            // Q_CMD, and what follows the chains without an event.
            return true;
    }
}

/// Of a pending register. A write clears bits, and a read sees no bit that is set again.
bool changes_bit(const Access& access, std::uint32_t bits) {
    return (bits & (access.write ? access.value : ~access.value)) != 0;
}

/// The driver sets the whole card up again, or stops all of it.
bool depends_on_driver(std::uint32_t offset, std::uint32_t raised) {
    return offset == REG_Q_CMD || ((offset == REG_Q_STATE || offset == REG_Q_HOST) &&
                                   (raised & spec::bit(EVENT_QUEUE)) != 0);
}

}  // namespace

bool concerns_only_the_firmware(const Access& access) {
    const std::uint32_t address = access.address;
    if (inside(address, RETAINED_BASE, RETAINED_SIZE) || inside(address, SETTINGS_BASE, 0x1000) ||
        inside(address, COMMAND_BASE, COMMAND_SIZE)) {
        return true;
    }
    switch (address) {
        case spec::reg(REG_HW_ID):
        case spec::reg(REG_HW_CAPS):
        case spec::reg(REG_START_CAUSE):
        case spec::reg(REG_BOOT_COUNT):
        case spec::reg(REG_TIME_US):
        case spec::reg(REG_TIME_S):
        case spec::reg(REG_TIMER_CMP):
        case spec::reg(REG_TIMER_ON):
        case spec::reg(REG_WDOG_FEED):
        case spec::reg(REG_FW_STATE):
        case spec::reg(REG_FEAT_OFFER_LOW):
        case spec::reg(REG_FEAT_OFFER_HIGH):
        case spec::reg(REG_LINK_STATE):
        case spec::reg(REG_LINK_RATE):
        case spec::reg(REG_MB_STATE):
            return true;
        default:
            return false;
    }
}

bool depend(const Access& access, const Event& event, std::uint32_t raised,
            const spec::Numbers& numbers) {
    // A loss changes nothing before the next change of its event.
    if (event.kind == Kind::lose || concerns_only_the_firmware(access)) {
        return false;
    }
    const bool whole = event.queue == Event::kWholeCard;
    const std::uint32_t address = access.address;
    if (const auto queue = spec::queue_register(address, numbers.queues())) {
        return whole
                   ? depends_on_driver(queue->offset, raised)
                   : queue->queue == event.queue && depends_on_queue(queue->offset, access, raised);
    }
    switch (address) {
        case spec::reg(REG_CC_STATE):
        case spec::reg(REG_CC_SEQ):
            return (raised & spec::bit(EVENT_CTRL)) != 0;
        case spec::reg(REG_CC_DONE):
            // The queue looks at its ring again.
            return whole || (raised & spec::bit(EVENT_CTRL)) != 0;
        case spec::reg(REG_RESET_DONE):
            // It needs queues that are DISABLED, and nothing but the firmware leaves this state.
            return whole;
        case spec::reg(REG_TBL_GEN):
        case spec::reg(REG_TBL_OLDEST):
            return (raised & spec::bit(EVENT_TABLE)) != 0;
        case spec::reg(REG_ERR_STICKY):
            return (raised & spec::bit(EVENT_FATAL)) != 0;
        case spec::reg(REG_HOST_STATUS):
        case spec::reg(REG_HOST_STATE):
        case spec::reg(REG_FEAT_DRIVER_LOW):
        case spec::reg(REG_FEAT_DRIVER_HIGH):
            return (raised & spec::bit(EVENT_HOST)) != 0;
        case spec::reg(REG_QUEUE_PENDING):
            return (raised & spec::bit(EVENT_QUEUE)) != 0 &&
                   (whole || changes_bit(access, spec::bit(event.queue)));
        case spec::reg(REG_EV_PENDING):
            return changes_bit(access, raised);
        case spec::reg(REG_TBL_CTL):
            return (raised & spec::bit(EVENT_TABLE)) != 0 ||
                   (access.value == kCommit && meets_settings(event));
        default:
            return true;
    }
}

bool depend(const Event& first, const Event& second) {
    return first.queue == second.queue || first.queue == Event::kWholeCard ||
           second.queue == Event::kWholeCard || first.kind == Kind::lose ||
           second.kind == Kind::lose;
}

}  // namespace nic::explore
