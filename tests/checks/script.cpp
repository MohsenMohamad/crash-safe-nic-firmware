#include "script.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <string_view>
#include <vector>

#include "host/checks/check.hpp"
#include "host/checks/record_check.hpp"
#include "host/checks/spec.hpp"
#include "host/checks/suite.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"

namespace script {

namespace spec = nic::checks::spec;
using nic::Observed;

std::uint64_t Script::add(Observed kind, std::uint32_t address, std::uint32_t value) {
    entries_.push_back({.number = entries_.size(),
                        .time_ns = now_ns_,
                        .address = address,
                        .value = value,
                        .kind = kind});
    return entries_.back().number;
}

std::uint64_t Script::read_at(std::uint32_t address, std::uint32_t value) {
    const std::uint64_t number = add(Observed::read, address, value);
    now_ns_ += spec::kAccessNs;
    return number;
}

std::uint64_t Script::write_at(std::uint32_t address, std::uint32_t value) {
    const std::uint64_t number = add(Observed::write, address, value);
    now_ns_ += spec::kAccessNs;
    return number;
}

std::uint64_t Script::read(std::uint32_t offset, std::uint32_t value) {
    return read_at(spec::reg(offset), value);
}

std::uint64_t Script::write(std::uint32_t offset, std::uint32_t value) {
    return write_at(spec::reg(offset), value);
}

std::uint64_t Script::time() {
    pass_time_ = now_us();
    return read(REG_TIME_US, pass_time_);
}

std::uint64_t Script::level(std::uint32_t offset, std::uint32_t value) {
    return add(Observed::level, spec::reg(offset), value);
}

std::uint64_t Script::pending(std::uint32_t event) {
    return add(Observed::pending, spec::reg(REG_EV_PENDING), spec::bit(event));
}

std::uint64_t Script::pending_queue(std::uint32_t queue) {
    return add(Observed::pending, spec::reg(REG_QUEUE_PENDING), 1U << queue);
}

std::uint64_t Script::start(std::uint32_t cause) { return add(Observed::cpu_start, 0, cause); }

void Script::wake(std::uint32_t events) {
    add(Observed::wait_end);
    begin_pass(events);
}

void Script::begin_pass(std::uint32_t events) {
    add(Observed::pass_begin);
    time();
    read(REG_EV_PENDING, events);
}

std::uint64_t Script::clear(std::uint32_t event) { return write(REG_EV_PENDING, spec::bit(event)); }

std::uint64_t Script::feed() { return write(REG_WDOG_FEED, 0); }

std::uint64_t Script::end_pass() {
    feed();
    return add(Observed::pass_end);
}

void Script::close() { add(Observed::closed); }

void Script::play(nic::checks::Suite& suite) const {
    auto call = calls_.begin();
    for (const nic::Observation& entry : entries_) {
        for (; call != calls_.end() && call->first <= entry.number; ++call) {
            call->second(suite);
        }
        suite.observe(entry);
    }
}

nic::checks::Tally tally_of(const std::vector<nic::Observation>& entries) {
    nic::checks::Tally tally;
    for (const nic::Observation& entry : entries) {
        if (entry.kind == Observed::read || entry.kind == Observed::write) {
            tally.add(entry.address, entry.value, entry.kind == Observed::write);
        }
    }
    return tally;
}

namespace {

std::vector<nic::checks::Violation> judge(const Script& record, const Setting& setting) {
    nic::checks::Suite suite{setting.profile, setting.options, setting.cpu, setting.stage};
    suite.time().limit_lost_events(setting.limit_lost_events);
    record.play(suite);
    suite.finish(tally_of(record.entries()));
    return suite.violations();
}

}  // namespace

void expect_pass(const Script& record, const Setting& setting) {
    for (const auto& violation : judge(record, setting)) {
        ADD_FAILURE() << to_string(violation);
    }
}

void expect_fail(const Script& record, nic::checks::CheckId check, std::string_view rule,
                 std::uint64_t entry, const Setting& setting) {
    const auto found = judge(record, setting);
    ASSERT_FALSE(found.empty()) << "no check fails";
    EXPECT_EQ(name(found.front().check), name(check)) << to_string(found.front());
    EXPECT_EQ(found.front().rule, rule) << to_string(found.front());
    EXPECT_EQ(found.front().entry, entry) << to_string(found.front());
    // Behind a gap in the record the other checks have nothing to go by.
    if (found.size() > 1 && check != nic::checks::CheckId::harness) {
        EXPECT_GT(found.at(1).entry, entry) << to_string(found.at(1));
    }
}

}  // namespace script
