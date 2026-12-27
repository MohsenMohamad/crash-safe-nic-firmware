#include "host/checks/record_check.hpp"

#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "host/checks/check.hpp"
#include "host/checks/pass_view.hpp"
#include "host/checks/spec.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"

namespace nic::checks {
namespace {

constexpr std::string_view kRule = "record";

std::string_view phase_name(Phase phase) {
    switch (phase) {
        case Phase::off:
            return "before the first CPU start";
        case Phase::start:
            return "in the start sequence";
        case Phase::pass:
            return "in a pass";
        case Phase::between:
            return "between two passes";
        case Phase::waiting:
            return "in a wait";
    }
    return "";
}

}  // namespace

void Tally::add(std::uint32_t address, std::uint32_t value, bool write) {
    constexpr std::uint64_t kPrime = 0x100000001B3;
    ++count_;
    hash_ = (hash_ ^ address) * kPrime;
    hash_ = (hash_ ^ value) * kPrime;
    hash_ = (hash_ ^ (write ? 1U : 0U)) * kPrime;
}

void RecordCheck::observe(const Observation& entry, const Timeline& before) {
    sampled();
    check_order(entry);
    // Most entries are accesses that end no command.
    const bool plain = entry.kind == Observed::read ||
                       (entry.kind == Observed::write && entry.address != spec::reg(REG_CC_DONE));
    if (before.stage >= 2 && (!plain || !unshown_.empty())) {
        check_told(entry, before);
    }
    switch (entry.kind) {
        case Observed::read:
        case Observed::write:
            check_access(entry, before.cpu.phase());
            break;
        case Observed::cpu_start:
            // Whether time moves after an access at which the CPU restarts is not defined.
            last_access_ns_.reset();
            break;
        case Observed::pass_begin:
        case Observed::pass_end:
        case Observed::wait_begin:
        case Observed::wait_end:
        case Observed::closed:
            check_marks(entry, before.cpu.phase());
            break;
        default:
            break;
    }
    last_ = entry;
}

/// From stage 2 on some checks need what the record does not hold.
void RecordCheck::check_told(const Observation& entry, const Timeline& before) {
    std::erase_if(unshown_, [&](std::uint32_t generation) {
        return before.host.bank(generation) != nullptr;
    });
    const auto need_bank = [&](std::uint32_t generation) {
        if (before.host.bank(generation) == nullptr) {
            unshown_.insert(generation);
        }
    };
    switch (entry.kind) {
        case Observed::level:
            if (entry.address == spec::reg(REG_CC_STATE) && (entry.value & 1U) != 0 &&
                !before.host.command()) {
                fail(entry, kRule, "command in the slot", "its bytes are told", "not told");
            }
            break;
        case Observed::classify_begin:
            if (!before.host.frames().contains(entry.address)) {
                fail(entry, kRule, std::format("frame {}", entry.address), "its bytes are told",
                     "not told");
            }
            need_bank(entry.value);
            break;
        case Observed::write:
            if (before.device.completes_command(entry)) {
                need_bank(before.device.generation());
                if (!unshown_.empty()) {
                    fail(entry, kRule, "active bank at CC_DONE", "shown before it", "not shown");
                }
            }
            break;
        case Observed::closed:
            if (!unshown_.empty()) {
                fail(entry, kRule, std::format("bank of generation {}", *unshown_.begin()), "shown",
                     "not shown");
            }
            break;
        default:
            break;
    }
}

void RecordCheck::reject(std::string_view call, std::string_view expected, std::string actual) {
    fail(last_.value_or(Observation{}), "stimulus", call, std::string{expected}, std::move(actual));
}

void RecordCheck::check_order(const Observation& entry) {
    const std::uint64_t expected = last_ ? last_->number + 1 : 0;
    if (entry.number != expected) {
        fail(entry, kRule, "entry number", std::to_string(expected), std::to_string(entry.number));
    }
    if (last_ && entry.time_ns < last_->time_ns) {
        fail(entry, kRule, "time in ns", std::format("{} or more", last_->time_ns),
             std::to_string(entry.time_ns));
    }
    if (last_ && last_->kind == Observed::closed) {
        fail(entry, kRule, "end of the record", "nothing after `closed`", "another entry");
    }
    if (!last_ && entry.kind != Observed::cpu_start) {
        fail(entry, kRule, "first entry", "cpu_start", "another entry");
    }
}

void RecordCheck::check_marks(const Observation& entry, Phase phase) {
    if (cpu_ == Cpu::test) {
        if (entry.kind != Observed::closed) {
            fail(entry, kRule, "mark", "none, because no firmware runs", "a mark of a pass");
        }
        return;
    }
    const auto require = [&](std::string_view mark, bool legal) {
        if (!legal) {
            fail(entry, kRule, mark, "at its place", std::string{phase_name(phase)});
        }
    };
    switch (entry.kind) {
        case Observed::pass_begin:
            require("pass_begin", phase == Phase::start || phase == Phase::between);
            break;
        case Observed::pass_end:
            require("pass_end", phase == Phase::pass);
            break;
        case Observed::wait_begin:
            require("wait_begin", phase == Phase::between);
            break;
        case Observed::wait_end:
            require("wait_end", phase == Phase::waiting);
            // Time may pass in a wait.
            last_access_ns_.reset();
            break;
        default:
            // The start sequence has no mark for its end, so a run may end after it.
            require("closed", phase != Phase::pass);
            break;
    }
}

void RecordCheck::check_access(const Observation& entry, Phase phase) {
    tally_.add(entry.address, entry.value, entry.kind == Observed::write);
    if (cpu_ == Cpu::firmware && phase != Phase::start && phase != Phase::pass) {
        fail(entry, kRule, "access", "in the start sequence or in a pass",
             std::string{phase_name(phase)});
    }
    if (last_access_ns_) {
        const std::uint64_t next = *last_access_ns_ + spec::kAccessNs;
        if (cpu_ == Cpu::firmware ? entry.time_ns != next : entry.time_ns < next) {
            fail(entry, kRule, "time of the access in ns", std::to_string(next),
                 std::to_string(entry.time_ns));
        }
    }
    last_access_ns_ = entry.time_ns;
}

void RecordCheck::finish(const Tally& seen) {
    const Observation end = last_.value_or(Observation{});
    if (!last_ || last_->kind != Observed::closed) {
        fail(end, kRule, "last entry", "closed", "another entry, so the record is incomplete");
    }
    if (seen != tally_) {
        fail(end, kRule, "accesses seen by the scheduler",
             std::format("{} with hash {:x}", seen.count(), seen.hash()),
             std::format("{} with hash {:x} in the record", tally_.count(), tally_.hash()));
    }
}

}  // namespace nic::checks
