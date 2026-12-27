#include "host/checks/loop_check.hpp"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "host/checks/check.hpp"
#include "host/checks/device_view.hpp"
#include "host/checks/pass_view.hpp"
#include "host/checks/spec.hpp"
#include "host/checks/sweep.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/settings.h"

namespace nic::checks {
namespace {

struct LevelRegister {
    std::uint32_t address = 0;
    std::string_view name;
};

/// The registers that the handler of an event reads, from the table of
/// docs/plan.md. TIMER has none.
std::vector<LevelRegister> level_registers(std::uint32_t event, std::uint32_t queues) {
    switch (event) {
        case EVENT_FATAL:
            return {{.address = spec::reg(REG_ERR_STICKY), .name = "ERR_STICKY"}};
        case EVENT_HOST:
            return {{.address = spec::reg(REG_HOST_STATE), .name = "HOST_STATE"}};
        case EVENT_QUEUE: {
            std::vector<LevelRegister> registers;
            for (std::uint32_t left = queues; left != 0; left &= left - 1) {
                const auto queue = static_cast<std::uint32_t>(std::countr_zero(left));
                registers.push_back(
                    {.address = spec::queue_reg(queue, REG_Q_STATE), .name = "Q_STATE"});
                registers.push_back(
                    {.address = spec::queue_reg(queue, REG_Q_HOST), .name = "Q_HOST"});
            }
            return registers;
        }
        case EVENT_CTRL:
            return {{.address = spec::reg(REG_CC_STATE), .name = "CC_STATE"},
                    {.address = spec::reg(REG_CC_SEQ), .name = "CC_SEQ"}};
        case EVENT_TABLE:
            return {{.address = spec::reg(REG_TBL_OLDEST), .name = "TBL_OLDEST"},
                    {.address = spec::reg(REG_TBL_GEN), .name = "TBL_GEN"}};
        case EVENT_MBOX:
            return {{.address = spec::reg(REG_MB_STATE), .name = "MB_STATE"}};
        case EVENT_LINK:
            return {{.address = spec::reg(REG_LINK_STATE), .name = "LINK_STATE"},
                    {.address = spec::reg(REG_LINK_RATE), .name = "LINK_RATE"}};
        default:
            return {};
    }
}

bool reads(std::span<const Access> accesses, std::uint32_t address) {
    return std::ranges::any_of(
        accesses, [&](const Access& access) { return !access.write && access.address == address; });
}

/// All bits that reads of this register returned.
std::uint32_t bits_read(std::span<const Access> accesses, std::uint32_t address) {
    std::uint32_t bits = 0;
    for (const Access& access : accesses) {
        if (!access.write && access.address == address) {
            bits |= access.value;
        }
    }
    return bits;
}

}  // namespace

void LoopCheck::observe(const Observation& entry, const Timeline& before) {
    if (!before.device.identity_matches()) {
        return;
    }
    const PassView& cpu = before.cpu;
    switch (entry.kind) {
        case Observed::read:
        case Observed::write:
            if (cpu.phase() == Phase::pass) {
                check_access(entry, before);
            }
            break;
        case Observed::pass_begin:
            // Without a wait only if a wait would have ended at once.
            if (cpu.phase() == Phase::between && cpu.last_pass_was_idle() && !waited_ &&
                before.device.events() == 0) {
                fail(entry, "loop", "after an idle pass", "a wait", "the next pass");
            }
            waited_ = false;
            break;
        case Observed::wait_begin:
            if (!cpu.last_pass_was_idle()) {
                fail(entry, "loop", "after a pass that ran a handler", "the next pass", "a wait");
            }
            waited_ = true;
            break;
        case Observed::pass_end:
            check_handler(entry, before);
            break;
        default:
            break;
    }
}

void LoopCheck::check_access(const Observation& entry, const Timeline& before) {
    if (before.cpu.accesses().size() == spec::kAccessesPerPass) {
        fail(entry, "LOP-04", "accesses of the pass", "256 at most", "257");
    }
    if (entry.kind != Observed::write) {
        if (before.stage >= 2) {
            check_repeated_read(entry, before.cpu);
        }
        return;
    }
    if (before.stage >= 2) {
        check_execution(entry, before);
    }
    if (before.cpu.served()) {
        check_later_write(entry, before);
    } else {
        check_first_write(entry, before);
    }
}

/// LOP-03: a handler does not wait for the hardware. A register that is read again and
/// again shows it.
void LoopCheck::check_repeated_read(const Observation& entry, const PassView& cpu) {
    constexpr std::ptrdiff_t kMost = 4;
    if (entry.address < REGISTER_BASE || entry.address >= SETTINGS_BASE ||
        entry.address == spec::reg(REG_TIME_US) || entry.address == spec::reg(REG_EV_PENDING) ||
        entry.address == spec::reg(REG_QUEUE_PENDING)) {
        return;
    }
    const auto earlier = std::ranges::count_if(cpu.accesses(), [&](const Access& access) {
        return !access.write && access.address == entry.address;
    });
    if (earlier >= kMost) {
        fail(entry, "LOP-03", std::format("reads of {} in the pass", hex(entry.address)),
             "4 at most", std::to_string(earlier + 1));
    }
}

/// Only an execution changes the settings: in the CTRL pass that starts it, or in a
/// TABLE pass if it waits (decision 43). The reset step does so too, from part 1 of stage 3
/// on.
void LoopCheck::check_execution(const Observation& entry, const Timeline& before) {
    const bool settings =
        entry.address == spec::reg(REG_TBL_CTL) ||
        (entry.address >= SETTINGS_BASE && entry.address - SETTINGS_BASE < 0x1000);
    const bool completion = before.device.completes_command(entry);
    if (!settings && !completion) {
        return;
    }
    const auto served = before.cpu.served();
    if ((served == EVENT_CTRL && before.command.started_in_this_pass()) ||
        (served == EVENT_TABLE && before.command.waits())) {
        return;
    }
    if (settings && before.part >= 1 && before.device.reset_requested() &&
        (served == EVENT_HOST || served == EVENT_QUEUE || served == EVENT_TIMER ||
         served == EVENT_TABLE)) {
        // The reset step.
        return;
    }
    fail(entry, "CCX-02", std::format("write of {}", hex(entry.address)),
         "in the CTRL pass that starts a command, or in a TABLE pass while one waits",
         served ? std::format("in another {} pass", event_names(spec::bit(*served)))
                : std::string{"before an event is served"});
}

/// Nothing was served yet in this pass.
void LoopCheck::check_first_write(const Observation& entry, const Timeline& before) {
    const PassView& cpu = before.cpu;
    if (entry.address == spec::reg(REG_WDOG_FEED)) {
        check_idle(entry, cpu);
        return;
    }
    if (entry.address == spec::reg(REG_QUEUE_PENDING)) {
        check_selection(entry, cpu, EVENT_QUEUE);
        check_queues(entry, before);
        check_early_reads(entry, before, EVENT_QUEUE);
        return;
    }
    if (entry.address != spec::reg(REG_EV_PENDING)) {
        fail(entry, "loop", "first write of a pass", "the clear of an event, or the feed",
             std::format("{} := {}", hex(entry.address), hex(entry.value)));
        return;
    }
    const std::uint32_t cleared = entry.value & spec::kClearableEvents;
    if (cleared == 0 && (entry.value & spec::bit(EVENT_QUEUE)) != 0) {
        // The bit of QUEUE is read-only here. The write to QUEUE_PENDING serves.
        return;
    }
    if (std::popcount(cleared) != 1) {
        fail(entry, "loop", "events cleared in a pass", "one", event_names(cleared));
        return;
    }
    const auto event = static_cast<std::uint32_t>(std::countr_zero(cleared));
    check_selection(entry, cpu, event);
    check_early_reads(entry, before, event);
}

void LoopCheck::check_selection(const Observation& entry, const PassView& cpu,
                                std::uint32_t event) {
    sampled();
    ++served_.at(event);
    const std::uint64_t run = cpu.runs() + 1;
    const Choice choice = cpu.choice();
    if ((choice.events & spec::bit(event)) != 0) {
        return;
    }
    if (!reads(cpu.accesses(), spec::reg(REG_EV_PENDING))) {
        fail(entry, "loop", "EV_PENDING before the clear", "read", "not read");
        return;
    }
    fail(entry, run % spec::kRotatingEvery == 0 ? "LOP-02" : "LOP-01",
         std::format("event served in run {}", run), event_names(choice.events),
         event_names(spec::bit(event)));
}

void LoopCheck::check_queues(const Observation& entry, const Timeline& before) {
    const std::uint32_t all = before.device.numbers().queue_mask();
    const std::uint32_t written = entry.value & all;
    const auto accesses = before.cpu.accesses();
    if (!reads(accesses, spec::reg(REG_QUEUE_PENDING))) {
        fail(entry, "loop", "QUEUE_PENDING before the clear", "read", "not read");
        return;
    }
    const bool may_be_all = (before.cpu.possible() & spec::bit(EVENT_QUEUE)) != 0;
    const bool must_be_all = (before.cpu.certain() & spec::bit(EVENT_QUEUE)) != 0;
    const bool as_read = std::ranges::any_of(accesses, [&](const Access& access) {
        return !access.write && access.address == spec::reg(REG_QUEUE_PENDING) &&
               (access.value & all) == written;
    });
    if ((may_be_all && written == all) || (!must_be_all && as_read)) {
        return;
    }
    fail(entry, "loop", "queues served",
         hex(must_be_all ? all : bits_read(accesses, spec::reg(REG_QUEUE_PENDING)) & all),
         hex(written));
}

void LoopCheck::check_early_reads(const Observation& entry, const Timeline& before,
                                  std::uint32_t event) {
    const std::uint32_t queues = entry.value & before.device.numbers().queue_mask();
    for (const LevelRegister& level : level_registers(event, queues)) {
        if (reads(before.cpu.accesses(), level.address)) {
            fail(entry, "DEV-05", std::format("order for {}", event_names(spec::bit(event))),
                 "the clear before the first read of the level",
                 std::format("{} was read before the clear", level.name));
        }
    }
}

/// The pass has served its event.
void LoopCheck::check_later_write(const Observation& entry, const Timeline& before) {
    const PassView& cpu = before.cpu;
    const bool queue_again = entry.address == spec::reg(REG_EV_PENDING) &&
                             cpu.served() == EVENT_QUEUE &&
                             (entry.value & spec::kClearableEvents) == 0;
    if ((entry.address == spec::reg(REG_EV_PENDING) && !queue_again) ||
        entry.address == spec::reg(REG_QUEUE_PENDING)) {
        fail(entry, "loop", "events cleared in a pass", "one", "a second clear");
    }
    if (entry.address == spec::reg(REG_ERR_STICKY)) {
        const std::uint32_t read = cpu.served() == EVENT_FATAL
                                       ? bits_read(cpu.after_clear(), spec::reg(REG_ERR_STICKY))
                                       : 0;
        if ((entry.value & ~read) != 0) {
            fail(entry, "FATAL handler", "bits written to ERR_STICKY",
                 std::format("only {}, which the handler read", hex(read)), hex(entry.value));
        }
    }
}

/// The pass ends without a handler.
void LoopCheck::check_idle(const Observation& entry, const PassView& cpu) {
    if (!reads(cpu.accesses(), spec::reg(REG_EV_PENDING))) {
        fail(entry, "loop", "EV_PENDING in a pass", "read", "not read");
        return;
    }
    if (const Choice choice = cpu.choice(); !choice.idle) {
        fail(entry, (cpu.runs() + 1) % spec::kRotatingEvery == 0 ? "LOP-02" : "LOP-01",
             std::format("event served in run {}", cpu.runs() + 1), event_names(choice.events),
             "none");
    }
}

void LoopCheck::check_handler(const Observation& entry, const Timeline& before) {
    const PassView& cpu = before.cpu;
    if (cpu.phase() != Phase::pass) {
        return;
    }
    if (!cpu.served()) {
        check_idle(entry, cpu);
        return;
    }
    const std::uint32_t event = *cpu.served();
    for (const LevelRegister& level : level_registers(event, cpu.served_queues())) {
        if (!reads(cpu.after_clear(), level.address)) {
            fail(entry, "DEV-05", std::format("level of {}", event_names(spec::bit(event))),
                 std::format("{} is read after the clear", level.name),
                 std::format("no read of {}", hex(level.address)));
        }
    }
    if (event == EVENT_FATAL) {
        check_misuse(entry, cpu);
    }
    if (cpu.sweeps()) {
        ++sweeps_;
        if (const auto result = cpu.sweep(before.device); result.problem) {
            fail(entry, "LOP-05", std::format("sweep of {}", result.problem->field),
                 result.problem->expected, result.problem->actual);
        }
    }
}

void LoopCheck::check_misuse(const Observation& entry, const PassView& cpu) {
    std::uint32_t written = 0;
    std::uint32_t first_read = 0;
    for (const Access& access : cpu.after_clear()) {
        if (access.address != spec::reg(REG_ERR_STICKY)) {
            continue;
        }
        if (access.write) {
            written |= access.value;
        } else if (first_read == 0) {
            first_read = access.value;
        }
    }
    if ((first_read & ~written) != 0) {
        fail(entry, "FATAL handler", "bits written back to ERR_STICKY", hex(first_read),
             hex(written));
    }
}

}  // namespace nic::checks
