#include "bench.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <initializer_list>
#include <iostream>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

#include "host/checks/check.hpp"
#include "host/checks/journal.hpp"
#include "host/checks/spec.hpp"
#include "host/checks/suite.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"

namespace directed {

namespace spec = nic::checks::spec;
using nic::checks::CheckId;

namespace {

// Behind this many passes a loop that should have become idle is given up.
constexpr int kPassLimit = 10'000;

constexpr std::array<CheckId, 7> kChecks = {CheckId::harness, CheckId::registers, CheckId::loop,
                                            CheckId::time,    CheckId::trace,     CheckId::host,
                                            CheckId::restart};

nic::checks::Suite& without_checks_off(nic::checks::Suite& suite) {
    for (const CheckId check : checks_off()) {
        suite.leave_out(check);
    }
    return suite;
}

void report(nic::checks::Suite& suite, const nic::checks::Tally& tally,
            std::initializer_list<CheckId> needed) {
    suite.finish(tally);
    for (const auto& violation : suite.violations()) {
        if (violation.check == CheckId::harness) {
            no_verdict(to_string(violation));
        } else {
            ADD_FAILURE() << to_string(violation);
        }
    }
    if (checks_off().empty()) {
        if (const std::string idle = suite.idle_checks(needed); !idle.empty()) {
            no_verdict("nothing to judge for " + idle);
        }
    }
}

}  // namespace

void Row::trigger(bool seen, std::string_view what) {
    EXPECT_TRUE(seen) << "TRIGGER missing: " << what;
    if (seen) {
        triggered_ = true;
        std::cout << "TRIGGER " << what << '\n';
    }
}

void Row::TearDown() { EXPECT_TRUE(triggered_) << "TRIGGER missing"; }

void no_verdict(std::string_view reason) {
    // tools/nict/results.py turns the failure into an ERROR.
    std::cout << "NICT_STATE ERROR " << reason << '\n';
    ADD_FAILURE() << reason;
}

std::vector<CheckId> checks_off() {
    // NOLINTNEXTLINE(concurrency-mt-unsafe): nothing writes the environment.
    const char* wanted = std::getenv("NICT_CHECK_OFF");
    std::vector<CheckId> checks;
    for (const auto part : std::views::split(std::string_view{wanted ? wanted : ""}, ',')) {
        const std::string_view name{part};
        const auto* const found = std::ranges::find(
            kChecks, name, [](CheckId check) { return nic::checks::name(check); });
        if (found == kChecks.end()) {
            no_verdict(std::format("NICT_CHECK_OFF names no check: {}", name));
        } else {
            checks.push_back(*found);
        }
    }
    return checks;
}

Bench::Bench(const nic::PowerOn& options, nic::Profile profile)
    : suite_{profile, options},
      machine_{(without_checks_off(suite_), nic::make_machine(profile, options, *this, *this))} {}

void Bench::observe(const nic::Observation& entry) noexcept {
    suite_.observe(entry);
    if (keep_entries_) {
        entries_.push_back(entry);
    }
}

void Bench::before(const nic::Access& access, nic::Stimulus& /*stimulus*/) noexcept {
    if (on_before) {
        on_before(access);
    }
}

void Bench::after(const nic::Access& access, nic::Stimulus& /*stimulus*/) noexcept {
    tally_.add(access.address, access.value, access.write);
    if (on_after) {
        on_after(access);
    }
}

const nic::checks::StartRecord& Bench::start(std::size_t index) const {
    static const nic::checks::StartRecord kNone;
    const auto starts = suite_.journal().starts();
    if (index >= starts.size()) {
        ADD_FAILURE() << "CPU start " << index << " did not happen";
        return kNone;
    }
    return starts[index];
}

nic::checks::PassRecord Bench::run(std::uint64_t number, std::size_t start) const {
    if (const auto* found = this->start(start).run(number)) {
        return *found;
    }
    ADD_FAILURE() << "run " << number << " did not happen";
    return {};
}

std::optional<std::uint32_t> Bench::value(std::uint32_t address) const {
    return suite_.timeline().device.value(address, machine_->now_ns());
}

void Bench::clear_start() {
    // The start sequence, eight runs, and the idle pass that ends in the wait.
    for (int call = 0; call < 10; ++call) {
        machine_->run_pass();
    }
    EXPECT_EQ(start().events(1, 100), (std::vector<std::uint32_t>{0, 1, 2, 3, 4, 5, 6, 7}));
    EXPECT_TRUE(cpu().last_pass_was_idle()) << "the clear start does not end in a wait";
}

void Bench::drain() {
    for (int pass = 0; pass < kPassLimit; ++pass) {
        if (cpu().last_pass_was_idle() && suite_.timeline().device.events() == 0) {
            return;
        }
        machine_->run_pass();
    }
    ADD_FAILURE() << "the loop does not become idle";
}

void Bench::raise(std::uint32_t event) {
    event == EVENT_QUEUE ? machine_->raise_queue(0) : machine_->raise_event(event);
}

void Bench::change(std::uint32_t event) {
    static constexpr std::array<std::uint8_t, 2> kUnknownCommand = {0xFF, 0xFF};
    static constexpr std::array<std::uint8_t, 4> kNoRequest = {0, 0, 0, 0};
    switch (event) {
        case EVENT_FATAL:
            machine_->set_misuse(1);
            break;
        case EVENT_HOST:
            machine_->set_driver_ok((std::uint64_t{spec::kFeaturesHigh} << 32U) |
                                    spec::kFeaturesLow);
            break;
        case EVENT_QUEUE:
            machine_->set_host_enable(0, true);
            break;
        case EVENT_CTRL:
            machine_->post_command(kUnknownCommand);
            break;
        case EVENT_TABLE:
            machine_->hold_old_generation(true);
            break;
        case EVENT_MBOX:
            machine_->post_request(kNoRequest);
            break;
        case EVENT_LINK:
            machine_->set_link(false, 0);
            break;
        default:
            ADD_FAILURE() << "event " << event << " has no level";
            break;
    }
}

void Bench::keep_pending(const std::vector<std::uint32_t>& events) {
    on_after = [this, events](const nic::Access& access) {
        for (const std::uint32_t event : events) {
            if (clears(access, event)) {
                raise(event);
            }
        }
    };
}

void Bench::finish(std::initializer_list<CheckId> needed) {
    machine_->close();
    report(suite_, tally_, needed);
}

DeviceBench::DeviceBench(std::uint32_t time_us)
    : options_{.time_us = time_us, .hw_id = {}, .interface_version = {}},
      suite_{nic::Profile::primary, options_, nic::checks::Cpu::test},
      device_{
          (without_checks_off(suite_), nic::make_device(nic::Profile::primary, options_, *this))} {}

void DeviceBench::observe(const nic::Observation& entry) noexcept {
    suite_.observe(entry);
    timer_fired_ |= entry.kind == nic::Observed::level &&
                    entry.address == spec::reg(REG_TIMER_ON) && entry.value == 0;
}

std::uint32_t DeviceBench::read(std::uint32_t offset) {
    const std::uint32_t address = spec::reg(offset);
    const std::uint32_t value = device_->read(address);
    tally_.add(address, value, false);
    return value;
}

void DeviceBench::write(std::uint32_t offset, std::uint32_t value) {
    const std::uint32_t address = spec::reg(offset);
    device_->write(address, value);
    tally_.add(address, value, true);
}

void DeviceBench::finish() {
    device_->close();
    report(suite_, tally_, {CheckId::harness, CheckId::registers});
}

bool clears(const nic::Access& access, std::uint32_t event) {
    if (event == EVENT_QUEUE) {
        return access.write && access.address == spec::reg(REG_QUEUE_PENDING);
    }
    return access.write && access.address == spec::reg(REG_EV_PENDING) &&
           (access.value & spec::bit(event)) != 0;
}

Level level_of(std::uint32_t event) {
    switch (event) {
        case EVENT_FATAL:
            return {.addresses = {spec::reg(REG_ERR_STICKY)},
                    .changed = spec::reg(REG_ERR_STICKY),
                    .changed_value = 1};
        case EVENT_HOST:
            return {.addresses = {spec::reg(REG_HOST_STATE)},
                    .changed = spec::reg(REG_HOST_STATE),
                    .changed_value = 2};
        case EVENT_QUEUE: {
            Level level{
                .addresses = {}, .changed = spec::queue_reg(0, REG_Q_HOST), .changed_value = 1};
            for (std::uint32_t queue = 0; queue < 9; ++queue) {
                level.addresses.push_back(spec::queue_reg(queue, REG_Q_STATE));
                level.addresses.push_back(spec::queue_reg(queue, REG_Q_HOST));
            }
            return level;
        }
        case EVENT_CTRL:
            return {.addresses = {spec::reg(REG_CC_STATE), spec::reg(REG_CC_SEQ)},
                    .changed = spec::reg(REG_CC_STATE),
                    .changed_value = 0x00020001};
        case EVENT_TABLE:
            return {.addresses = {spec::reg(REG_TBL_OLDEST), spec::reg(REG_TBL_GEN)},
                    .changed = spec::reg(REG_TBL_OLDEST),
                    .changed_value = 0xFFFFFFFF};
        case EVENT_MBOX:
            return {.addresses = {spec::reg(REG_MB_STATE)},
                    .changed = spec::reg(REG_MB_STATE),
                    .changed_value = 0x00040001};
        case EVENT_LINK:
            return {.addresses = {spec::reg(REG_LINK_STATE), spec::reg(REG_LINK_RATE)},
                    .changed = spec::reg(REG_LINK_STATE),
                    .changed_value = 0};
        default:
            return {};
    }
}

std::string event_name(const testing::TestParamInfo<std::uint32_t>& info) {
    return std::string{spec::kEventNames.at(info.param)};
}

}  // namespace directed
