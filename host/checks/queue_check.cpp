#include "host/checks/queue_check.hpp"

#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "host/checks/check.hpp"
#include "host/checks/device_view.hpp"
#include "host/checks/limits.hpp"
#include "host/checks/pass_view.hpp"
#include "host/checks/spec.hpp"
#include "host/checks/sweep.hpp"
#include "host/reference/ring.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"

namespace nic::checks {
namespace {

constexpr std::uint32_t kDisabledByHost = 13;
constexpr std::uint32_t kReset = 11;
/// f = floor(C / 1024), docs/spec/qos.md.
constexpr std::uint32_t kFloorDivisor = 1'024;

struct Found {
    std::size_t index = 0;
    std::uint32_t value = 0;
};

/// The last access of this kind to a register.
std::optional<Found> last(std::span<const Access> accesses, std::uint32_t address, bool write) {
    for (std::size_t i = accesses.size(); i != 0; --i) {
        const Access& access = accesses[i - 1];
        if (access.address == address && access.write == write) {
            return Found{.index = i - 1, .value = access.value};
        }
    }
    return std::nullopt;
}

/// The queues whose reconciler the pass must call.
std::uint32_t called_queues(const Timeline& before) {
    switch (before.cpu.served().value_or(EVENT_COUNT)) {
        case EVENT_QUEUE:
            return before.cpu.served_queues();
        case EVENT_HOST:
            return before.device.numbers().queue_mask();
        default:
            return 0;
    }
}

/// What the call of this queue has read, and the command that follows from it.
struct Call {
    std::optional<Found> host_state;
    std::optional<Found> state;
    std::optional<Found> host;

    Call(std::span<const Access> accesses, std::uint32_t queue)
        : host_state{last(accesses, spec::reg(REG_HOST_STATE), false)},
          state{last(accesses, spec::queue_reg(queue, REG_Q_STATE), false)},
          host{last(accesses, spec::queue_reg(queue, REG_Q_HOST), false)} {}

    [[nodiscard]] bool complete() const { return host_state && state && host; }
    [[nodiscard]] bool starts(const DeviceView& device) const {
        return host_state && state && host && host_state->value == spec::kDriverOk &&
               state->value == spec::kDisabled && (host->value & 1U) != 0 &&
               may_negotiate(device.features());
    }
    [[nodiscard]] std::string describe() const {
        const auto shown = [](const std::optional<Found>& found) {
            return found ? std::to_string(found->value) : std::string{"not read"};
        };
        return std::format("HOST_STATE {}, Q_STATE {}, Q_HOST {}", shown(host_state), shown(state),
                           shown(host));
    }
};

}  // namespace

void QueueCheck::observe(const Observation& entry, const Timeline& before) {
    if (before.part == 0 || !before.device.identity_matches()) {
        return;
    }
    if (refused_ || entry.kind == Observed::refused) {
        check_refused(entry);
    }
    if (entry.kind == Observed::pass_end) {
        check_calls(entry, before);
    }
    const auto written = spec::queue_register(entry.address, before.device.numbers().queues());
    if (entry.kind == Observed::write && written && written->offset == REG_Q_CMD) {
        check_command(entry, before, written->queue);
    }
    follow(entry);
}

/// `refused` stands right behind the write of an illegal command, and nowhere else.
void QueueCheck::check_refused(const Observation& entry) {
    if (!refused_) {
        if (entry.kind == Observed::refused) {
            fail(entry, "QUE-02", std::format("command at {}", hex(entry.address)), "accepted",
                 "refused");
        }
        return;
    }
    const Observation write = *refused_;
    refused_.reset();
    if (entry.kind != Observed::refused || entry.address != write.address) {
        fail(entry, "QUE-02", std::format("illegal command at {}", hex(write.address)), "refused",
             "accepted");
    } else if (entry.value != explained_) {
        fail(entry, "QUE-02",
             std::format("race that explains the command at {}", hex(write.address)),
             std::format("R{}", explained_), std::format("R{}", entry.value));
    }
}

void QueueCheck::check_command(const Observation& entry, const Timeline& before,
                               std::uint32_t queue) {
    sampled();
    const auto accesses = before.cpu.after_clear();
    if ((called_queues(before) & (1U << queue)) == 0) {
        fail(entry, "QRC-01", std::format("command for queue {}", queue),
             "in a HOST pass, or in the QUEUE pass that serves it", "in another pass");
        return;
    }
    if (last(accesses, entry.address, true)) {
        fail(entry, "QRC-01", std::format("commands for queue {} in the pass", queue), "one",
             "a second one");
        return;
    }
    const Call call{accesses, queue};
    const bool ordered =
        call.host_state && call.state && call.host_state->index < call.state->index;
    const bool disabled = call.state && call.state->value == spec::kDisabled;
    if (entry.value == spec::kStartQueue ? !call.starts(before.device) || !ordered : disabled) {
        fail(entry, "QRC-01", std::format("command {} for queue {}", entry.value, queue),
             disabled && call.starts(before.device) ? "START, with HOST_STATE read before Q_STATE"
                                                    : "none",
             call.describe());
        return;
    }
    if ((before.device.misuse_of(entry) & 1U) != 0) {
        refused_ = entry;
        explained_ = reset_since_ ? kReset : kDisabledByHost;
    }
}

/// QRC-01 at the end of a pass: no START is missing.
void QueueCheck::check_calls(const Observation& entry, const Timeline& before) {
    const auto accesses = before.cpu.after_clear();
    const std::uint32_t called = called_queues(before);
    const auto host_state = last(accesses, spec::reg(REG_HOST_STATE), false);
    for (std::uint32_t queue = 0; queue < before.device.numbers().queues(); ++queue) {
        if ((called & (1U << queue)) == 0) {
            continue;
        }
        const Call call{accesses, queue};
        const bool started = last(accesses, spec::queue_reg(queue, REG_Q_CMD), true).has_value();
        const bool may_start = (!call.state || call.state->value == spec::kDisabled) &&
                               (!call.host || (call.host->value & 1U) != 0) &&
                               (!host_state || host_state->value == spec::kDriverOk);
        if (may_start && !call.complete()) {
            fail(entry, "QRC-01", std::format("call for queue {}", queue),
                 "HOST_STATE, Q_STATE and Q_HOST are read", call.describe());
        } else if (call.starts(before.device) && !started) {
            fail(entry, "QRC-01", std::format("command for queue {}", queue), "START", "none");
        }
    }
}

void QueueCheck::follow(const Observation& entry) {
    if (entry.kind == Observed::level && entry.address == spec::reg(REG_HOST_STATE)) {
        reset_since_ |= (entry.value & spec::kResetRequest) != 0;
    } else if (entry.kind == Observed::read && entry.address == spec::reg(REG_HOST_STATE)) {
        reset_since_ = false;
    } else if (entry.kind == Observed::cpu_start) {
        refused_.reset();
    }
}

void RateCheck::observe(const Observation& entry, const Timeline& before) {
    if (before.part == 0 || entry.kind != Observed::write) {
        return;
    }
    const std::uint32_t queues = before.device.numbers().queues();
    const auto written = spec::queue_register(entry.address, queues);
    if (!written || reference::direction_of(written->queue, before.device.numbers().pairs) !=
                        reference::Direction::transmit) {
        return;
    }
    check_write(entry, before, *written);
}

void RateCheck::check_write(const Observation& entry, const Timeline& before,
                            const spec::QueueRegister& written) {
    const std::uint32_t queues = before.device.numbers().queues();
    const auto accesses = before.cpu.after_clear();
    const auto read = last(accesses, spec::reg(REG_LINK_RATE), false);
    const std::uint32_t link_rate =
        read ? read->value
             : before.device.value(spec::reg(REG_LINK_RATE), entry.time_ns).value_or(0);
    if (written.offset == REG_Q_RATE) {
        sampled();
        std::uint64_t sum = entry.value;
        for (std::uint32_t queue = 1; queue + 1 < queues; queue += 2) {
            sum += queue == written.queue
                       ? 0
                       : before.device.value(spec::queue_reg(queue, REG_Q_RATE), entry.time_ns)
                             .value_or(0);
        }
        if (sum > link_rate) {
            fail(entry, "QOS-13", "sum of Q_RATE", std::format("{} at most", link_rate),
                 std::to_string(sum));
        }
    }
    if (written.offset != REG_Q_CMD || entry.value != spec::kStartQueue) {
        return;
    }
    sampled();
    const auto check = [&](std::uint32_t offset, std::string_view name, std::uint32_t expected) {
        const auto value = last(accesses, spec::queue_reg(written.queue, offset), true);
        if (!value || value->value != expected) {
            fail(entry, "QRC-04", std::format("{} of queue {} before START", name, written.queue),
                 std::to_string(expected),
                 value ? std::to_string(value->value) : std::string{"not written in this pass"});
        }
    };
    check(REG_Q_RATE, "Q_RATE", link_rate / kFloorDivisor);
    check(REG_Q_BURST, "Q_BURST", spec::kStartBurst);
}

}  // namespace nic::checks
