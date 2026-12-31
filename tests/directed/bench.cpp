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
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

#include "host/checks/check.hpp"
#include "host/checks/journal.hpp"
#include "host/checks/judged.hpp"
#include "host/checks/spec.hpp"
#include "host/checks/suite.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"
#include "stimuli.hpp"

namespace directed {

namespace spec = nic::checks::spec;
using nic::checks::CheckId;

namespace {

// Behind this many passes a loop that should have become idle is given up.
constexpr int kPassLimit = 10'000;

constexpr std::array kChecks = {
    CheckId::harness,    CheckId::registers, CheckId::loop,        CheckId::time, CheckId::trace,
    CheckId::host,       CheckId::restart,   CheckId::acknowledge, CheckId::bank, CheckId::window,
    CheckId::classifier, CheckId::ring,      CheckId::chain,       CheckId::dma,  CheckId::count,
    CheckId::notify,     CheckId::queue,     CheckId::rate,        CheckId::drain};

nic::checks::Judgement judgement() {
    return {.stage = built_stage(),
            .part = built_part(),
            .card_part = built_card_part(),
            .left_out = checks_off()};
}

void report(const nic::checks::Suite& suite, std::initializer_list<CheckId> needed) {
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

std::optional<std::uint32_t> outcome_of(const std::map<std::uint64_t, std::uint32_t>& outcomes,
                                        std::uint64_t frame) {
    const auto found = outcomes.find(frame);
    return found == outcomes.end() ? std::nullopt : std::optional{found->second};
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

namespace {

bool is_commit(const nic::Observation& entry) {
    return entry.kind == nic::Observed::write && entry.address == spec::reg(REG_TBL_CTL) &&
           entry.value == 2;
}

}  // namespace

Bench::Bench(const nic::PowerOn& options, nic::Profile profile)
    : machine_{std::make_unique<nic::checks::JudgedMachine>(profile, options, judgement(),
                                                            nic::make_machine, this, this)} {}

Bench::~Bench() {
    if (!finished_) {
        finish({});
    }
}

void Bench::observe(const nic::Observation& entry) noexcept {
    if (keep_entries_) {
        entries_.push_back(entry);
    }
    if (entry.kind == nic::Observed::classify_end) {
        outcomes_[entry.address] = entry.value;
    } else if (entry.kind == nic::Observed::write && entry.address == spec::reg(REG_CC_DONE)) {
        answers_.push_back(entry.value);
    } else if (is_commit(entry)) {
        commits_.push_back(entry.time_ns);
    } else if (entry.kind == nic::Observed::level && entry.address == spec::reg(REG_CC_SEQ)) {
        ++commands_;
    }
    if (on_entry) {
        on_entry(entry);
    }
}

std::optional<std::uint32_t> Bench::outcome(std::uint64_t frame) const {
    return outcome_of(outcomes_, frame);
}

void Bench::before(const nic::Access& access, nic::Stimulus& /*stimulus*/) noexcept {
    if (on_before) {
        on_before(access);
    }
}

void Bench::after(const nic::Access& access, nic::Stimulus& /*stimulus*/) noexcept {
    if (on_after) {
        on_after(access);
    }
}

const nic::checks::StartRecord& Bench::start(std::size_t index) const {
    static const nic::checks::StartRecord kNone;
    const auto starts = journal().starts();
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
    return suite().timeline().device.value(address, machine_->now_ns());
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
        if (cpu().last_pass_was_idle() && suite().timeline().device.events() == 0) {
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
    switch (event) {
        case EVENT_FATAL:
            machine_->set_misuse(kMisuse);
            break;
        case EVENT_HOST:
            machine_->set_driver_ok(kAllFeatures);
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
            machine_->post_request(kDamagedRequest);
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

void Bench::keep_counters_only() {
    keep_entries_ = false;
    entries_.clear();
    suite().journal().keep_passes(false);
}

void Bench::finish(std::initializer_list<CheckId> needed) {
    finished_ = true;
    (void)machine_->finish();
    report(suite(), needed);
}

DeviceBench::DeviceBench(std::uint32_t time_us)
    : DeviceBench{nic::PowerOn{.time_us = time_us, .hw_id = {}, .interface_version = {}}} {}

DeviceBench::DeviceBench(const nic::PowerOn& options, nic::Profile profile)
    : device_{std::make_unique<nic::checks::JudgedDevice>(profile, options, judgement(),
                                                          nic::make_device, this)} {}

DeviceBench::~DeviceBench() {
    if (!finished_) {
        finish({});
    }
}

void DeviceBench::observe(const nic::Observation& entry) noexcept {
    if (keep_entries_) {
        entries_.push_back(entry);
    }
    timer_fired_ |= entry.kind == nic::Observed::level &&
                    entry.address == spec::reg(REG_TIMER_ON) && entry.value == 0;
    commits_ += is_commit(entry) ? 1 : 0;
    if (entry.kind == nic::Observed::classify_end) {
        outcomes_[entry.address] = entry.value;
    }
}

std::optional<std::uint32_t> DeviceBench::outcome(std::uint64_t frame) const {
    return outcome_of(outcomes_, frame);
}

std::uint32_t DeviceBench::read(std::uint32_t offset) { return device_->read(spec::reg(offset)); }

void DeviceBench::write(std::uint32_t offset, std::uint32_t value) {
    device_->write(spec::reg(offset), value);
}

void DeviceBench::finish(std::initializer_list<CheckId> needed) {
    finished_ = true;
    (void)device_->finish();
    report(suite(), needed);
}

bool clears(const nic::Access& access, std::uint32_t event) {
    if (event == EVENT_QUEUE) {
        return access.write && access.address == spec::reg(REG_QUEUE_PENDING);
    }
    return access.write && access.address == spec::reg(REG_EV_PENDING) &&
           (access.value & spec::bit(event)) != 0;
}

std::vector<std::uint32_t> levels_of(std::uint32_t event) {
    switch (event) {
        case EVENT_FATAL:
            return {spec::reg(REG_ERR_STICKY)};
        case EVENT_HOST:
            return {spec::reg(REG_HOST_STATE)};
        case EVENT_QUEUE: {
            std::vector<std::uint32_t> addresses;
            for (std::uint32_t queue = 0; queue < 9; ++queue) {
                addresses.push_back(spec::queue_reg(queue, REG_Q_STATE));
                addresses.push_back(spec::queue_reg(queue, REG_Q_HOST));
            }
            return addresses;
        }
        case EVENT_CTRL:
            return {spec::reg(REG_CC_STATE), spec::reg(REG_CC_SEQ)};
        case EVENT_TABLE:
            return {spec::reg(REG_TBL_OLDEST), spec::reg(REG_TBL_GEN)};
        case EVENT_MBOX:
            return {spec::reg(REG_MB_STATE)};
        case EVENT_LINK:
            return {spec::reg(REG_LINK_STATE), spec::reg(REG_LINK_RATE)};
        default:
            return {};
    }
}

std::string event_name(const testing::TestParamInfo<std::uint32_t>& info) {
    return std::string{spec::kEventNames.at(info.param)};
}

}  // namespace directed
