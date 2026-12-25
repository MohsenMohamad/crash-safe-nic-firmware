#include "exchange.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

#include "generator.hpp"
#include "host/checks/check.hpp"
#include "host/checks/spec.hpp"
#include "host/checks/suite.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/settings.h"

namespace script {

namespace spec = nic::checks::spec;
using nic::Observed;

namespace {

constexpr std::uint32_t kFeaturesLow = 0x00CF0020;
constexpr std::uint32_t kFeaturesHigh = 0x10200001;
constexpr std::size_t kBankWords = 0x580 / 4;

/// The table of docs/spec/host-interface.md, Reset.
nic::checks::BankWords reset_bank() {
    nic::checks::BankWords words(kBankWords, 0);
    words.at(SET_PAIRS / 4) = 1;
    words.at(SET_MAC_LOW / 4) = 0x43494E02;
    words.at(SET_MAC_HIGH / 4) = 0x00000100;
    return words;
}

Setting stage_2() {
    Setting setting;
    setting.stage = 2;
    return setting;
}

}  // namespace

Exchange::Exchange() : bank_{reset_bank()} {
    constexpr std::uint64_t kStartNs = 1'000'000;
    Generator generator;
    generator.record().tell([words = bank_](nic::checks::Suite& suite) { suite.show_bank(words); });
    generator.clear_start();
    record_ = generator.record();
    trace_count_ = generator.trace_count();
    record_.move_to(kStartNs);
    record_.level(REG_FEAT_DRIVER_LOW, kFeaturesLow);
    record_.level(REG_FEAT_DRIVER_HIGH, kFeaturesHigh);
    record_.level(REG_HOST_STATE, 2);
    record_.pending(EVENT_HOST);
    open_pass(EVENT_HOST);
    record_.read(REG_HOST_STATE, 2);
    trace(2, EVENT_HOST);
    end_pass();
    settle(false);
}

void Exchange::post(const std::vector<std::uint8_t>& bytes) {
    command_ = bytes;
    ++number_;
    state_ = (static_cast<std::uint32_t>(bytes.size()) << 16U) | 1U;
    record_.tell([bytes, now_ns = record_.now_ns()](nic::checks::Suite& suite) {
        suite.post_command(bytes, now_ns);
    });
    record_.level(REG_CC_SEQ, number_);
    record_.level(REG_CC_STATE, state_);
    record_.pending(EVENT_CTRL);
}

void Exchange::open_pass(std::uint32_t event) {
    record_.wake(spec::bit(event));
    record_.clear(event);
}

void Exchange::read_slot() {
    record_.read(REG_CC_STATE, state_);
    record_.read(REG_CC_SEQ, number_);
}

std::uint64_t Exchange::read_window(std::uint32_t offset) {
    std::uint32_t value = 0;
    for (std::uint32_t i = 0; i < 4 && offset + i < command_.size(); ++i) {
        value |= std::uint32_t{command_[offset + i]} << (8 * i);
    }
    return record_.read_at(COMMAND_BASE + offset, value);
}

std::uint64_t Exchange::trace(std::uint32_t code, std::uint32_t argument) {
    const std::uint32_t slot = spec::kTraceBase + (8 * (trace_count_ % spec::kTraceRecords));
    record_.read_at(spec::kTraceCountAddress, trace_count_);
    record_.write_at(slot, record_.pass_time());
    record_.write_at(slot + 4, code | 0xFF00U | (argument << 16U));
    return record_.write_at(spec::kTraceCountAddress, ++trace_count_);
}

void Exchange::read_table() {
    record_.read(REG_TBL_OLDEST, oldest_);
    record_.read(REG_TBL_GEN, generation_);
}

std::uint64_t Exchange::begin() {
    shadow_ = bank_;
    return record_.write(REG_TBL_CTL, 1);
}

std::uint64_t Exchange::edit(std::uint32_t offset, std::uint32_t value) {
    shadow_.at(offset / 4) = value;
    return record_.write_at(SETTINGS_BASE + offset, value);
}

std::uint64_t Exchange::commit() {
    const std::uint64_t number = record_.write(REG_TBL_CTL, 2);
    bank_ = shadow_;
    ++generation_;
    if (frame_open_) {
        record_.at_last_access()->pending(EVENT_TABLE);
    } else {
        oldest_ = generation_;
    }
    record_.tell([words = bank_](nic::checks::Suite& suite) { suite.show_bank(words); });
    return number;
}

std::uint64_t Exchange::done(std::uint32_t value) {
    record_.tell([words = bank_](nic::checks::Suite& suite) { suite.show_bank(words); });
    const std::uint64_t number = record_.write(REG_CC_DONE, value);
    record_.at_last_access()->pending(EVENT_CTRL);
    state_ = 0;
    return number;
}

void Exchange::settle(bool slot_emptied) {
    if (slot_emptied) {
        record_.begin_pass(spec::bit(EVENT_CTRL));
        record_.clear(EVENT_CTRL);
        record_.read(REG_CC_STATE, 0);
        record_.read(REG_CC_SEQ, number_);
        end_pass();
    }
    record_.begin_pass(0);
    end_pass();
    record_.add(Observed::wait_begin);
}

void Exchange::take(std::uint32_t code) {
    open_pass(EVENT_CTRL);
    read_slot();
    read_window(0);
    trace(4, code);
}

void Exchange::execute() {
    read_table();
    begin();
    edit(SET_VLAN, 0x20);
    commit();
    read_table();
    done(number_);
    trace(5, 0);
    end_pass();
}

void Exchange::start_frame(const std::vector<std::uint8_t>& bytes, std::uint64_t time_ns) {
    const auto start = [&] {
        record_.tell([bytes, time_ns, now_ns = record_.now_ns()](nic::checks::Suite& suite) {
            suite.receive(bytes, now_ns, time_ns);
        });
        record_.add(Observed::classify_begin, frames_, generation_);
    };
    // Inside a pass the frame follows the last access, at its time (BEH-01).
    const Observed last = record_.entries().back().kind;
    if (last == Observed::read || last == Observed::write) {
        const auto access = record_.at_last_access();
        start();
    } else {
        start();
    }
    frame_open_ = true;
    frame_end_ns_ = record_.entries().back().time_ns + time_ns;
}

std::uint64_t Exchange::end_frame(std::uint32_t value) {
    record_.move_to(std::max(record_.now_ns(), frame_end_ns_));
    const std::uint64_t number = record_.add(Observed::classify_end, frames_++, value);
    frame_open_ = false;
    if (oldest_ != generation_) {
        oldest_ = generation_;
        record_.level(REG_TBL_OLDEST, oldest_);
        record_.pending(EVENT_TABLE);
    }
    return number;
}

void Exchange::hold(bool on) {
    record_.tell([on](nic::checks::Suite& suite) { suite.hold_old_generation(on); });
    oldest_ = on ? generation_ - 1 : generation_;
    record_.level(REG_TBL_OLDEST, oldest_);
    record_.pending(EVENT_TABLE);
}

void Exchange::expect_pass() { script::expect_pass(record_, stage_2()); }

void Exchange::expect_fail(nic::checks::CheckId check, std::string_view rule, std::uint64_t entry) {
    record_.close();
    script::expect_fail(record_, check, rule, entry, stage_2());
}

}  // namespace script
