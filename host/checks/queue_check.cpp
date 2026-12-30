#include "host/checks/queue_check.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "host/checks/check.hpp"
#include "host/checks/device_view.hpp"
#include "host/checks/pass_view.hpp"
#include "host/checks/reconciler_view.hpp"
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

bool runs(std::uint32_t command) {
    return command == spec::kStartQueue || command == spec::kResumeQueue;
}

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

constexpr std::array<std::string_view, 7> kCommands = {"none",   "START",   "STOP", "ABORT",
                                                       "RESUME", "RELEASE", "FORCE"};

std::string_view command_name(std::uint32_t command) {
    return command < kCommands.size() ? kCommands.at(command) : "an unknown command";
}

/// The commands that the table allows.
std::string command_names(ReconcilerView::Answer answer) {
    std::string names;
    for (const std::uint32_t command : spec::SetBits{answer}) {
        names += (names.empty() ? "" : " or ") + std::string{command_name(command)};
    }
    return names;
}

/// What the call of a queue has read.
std::string describe(const ReconcilerView::Call& call) {
    const auto shown = [](const std::optional<std::uint32_t>& value) {
        return value ? std::to_string(*value) : std::string{"not read"};
    };
    return std::format("HOST_STATE {}, Q_STATE {}, Q_HOST {}", shown(call.host_state),
                       shown(call.state), shown(call.host));
}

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
    const ReconcilerView& reconciler = before.reconciler;
    const std::uint32_t all = before.device.numbers().queue_mask();
    if ((reconciler.callable(before.cpu, all) & (1U << queue)) == 0) {
        fail(entry, "QRC-01", std::format("command for queue {}", queue),
             "in a HOST pass, in the QUEUE pass that serves it, or in a TIMER pass behind its "
             "deadline",
             std::format("{} in another pass", command_name(entry.value)));
        return;
    }
    const ReconcilerView::Call& call = reconciler.call(queue);
    if (call.over) {
        fail(entry, "QRC-01", std::format("commands for queue {} in the pass", queue), "one",
             "a second one");
        return;
    }
    if (before.part < 2 && call.state.value_or(spec::kDisabled) != spec::kDisabled &&
        entry.value != spec::kStartQueue) {
        // The states behind DISABLED begin with part 2.
        return;
    }
    const auto answer = reconciler.answer(queue, before.device, before.cpu);
    const bool known = call.host_state && call.state && !call.outdated;
    const auto given = entry.value < kCommands.size() ? 1U << entry.value : 0U;
    // A deadline does not need Q_HOST, and neither does a call with one possible command.
    const bool host_known = call.host || answer == given || call.state == spec::kStopping ||
                            call.state == spec::kAborting;
    if (!known || !host_known || entry.value == 0 || (answer & given) == 0) {
        fail(entry, "QRC-01", std::format("{} for queue {}", command_name(entry.value), queue),
             known && host_known ? command_names(answer)
                                 : "HOST_STATE, then Q_STATE and Q_HOST are read before it",
             describe(call));
        return;
    }
    if ((before.device.misuse_of(entry) & 1U) != 0) {
        refused_ = entry;
        explained_ = reset_since_ ? kReset : kDisabledByHost;
    }
}

/// QRC-01 at the end of a pass: no command is missing.
void QueueCheck::check_calls(const Observation& entry, const Timeline& before) {
    const ReconcilerView& reconciler = before.reconciler;
    const std::uint32_t all = before.device.numbers().queue_mask();
    for (const std::uint32_t queue : spec::SetBits{reconciler.required(before.cpu, all)}) {
        const ReconcilerView::Call& call = reconciler.call(queue);
        if (call.over) {
            continue;
        }
        if (call.command && !call.state) {
            fail(entry, "QRC-06", std::format("second call for queue {} behind FORCE", queue),
                 "Q_STATE is read again", "it is not");
            continue;
        }
        const auto answer = reconciler.answer(queue, before.device, before.cpu);
        if (answer == 1U) {
            continue;
        }
        if ((answer & 1U) == 0) {
            fail(entry, call.command ? "QRC-06" : "QRC-01",
                 std::format("command for queue {}", queue), command_names(answer),
                 "none, with " + describe(call));
        } else if (!call.host_state || !call.state || !call.host) {
            fail(entry, "QRC-01", std::format("call for queue {}", queue),
                 "HOST_STATE, Q_STATE and Q_HOST are read", describe(call));
        }
    }
    if (before.part >= 2 && before.cpu.sweeps()) {
        check_ages(entry, before);
    }
}

/// A sweep looks at the age of each queue that it finds in RUN or ERROR.
void QueueCheck::check_ages(const Observation& entry, const Timeline& before) {
    const auto accesses = before.cpu.after_clear();
    const auto host_state = last(accesses, spec::reg(REG_HOST_STATE), false);
    if (!host_state || (host_state->value & spec::kResetRequest) != 0) {
        return;
    }
    for (std::uint32_t queue = 0; queue < before.device.numbers().queues(); ++queue) {
        const auto state = std::ranges::find_if(accesses, [&](const Access& access) {
            return !access.write && access.address == spec::queue_reg(queue, REG_Q_STATE);
        });
        const bool runs =
            state != accesses.end() && (state->value == spec::kRun || state->value == spec::kError);
        if (runs && !last(accesses, spec::queue_reg(queue, REG_Q_AGE_US), false)) {
            fail(entry, "HLT-01", std::format("Q_AGE_US of queue {} in the sweep", queue), "read",
                 "not read");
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
        // A start adds at most `f` until the next period (QRC-04), also above a link that has
        // become slower since the other queues got their rates.
        if (sum > link_rate && entry.value > link_rate / kFloorDivisor) {
            fail(entry, "QOS-13", "sum of Q_RATE", std::format("{} at most", link_rate),
                 std::to_string(sum));
        }
    }
    if (written.offset != REG_Q_CMD || !runs(entry.value)) {
        return;
    }
    sampled();
    const auto check = [&](std::uint32_t offset, std::string_view name, std::uint32_t expected) {
        const auto value = last(accesses, spec::queue_reg(written.queue, offset), true);
        if (!value || value->value != expected) {
            fail(entry, "QRC-04",
                 std::format("{} of queue {} before {}", name, written.queue,
                             command_name(entry.value)),
                 std::to_string(expected),
                 value ? std::to_string(value->value) : std::string{"not written in this pass"});
        }
    };
    check(REG_Q_RATE, "Q_RATE", link_rate / kFloorDivisor);
    check(REG_Q_BURST, "Q_BURST", spec::kStartBurst);
}

}  // namespace nic::checks
