#pragma once

#include <cstdint>
#include <string_view>
#include <vector>

#include "host/checks/bank.hpp"
#include "host/checks/check.hpp"
#include "interface/registers.h"
#include "script.hpp"

/// Records of stage 2 that are written by hand, step by step: a driver that is ready, and
/// commands and frames after it. Each step writes the right entries, and a test leaves
/// one out, adds one or changes a value.
namespace script {

class Exchange {
  public:
    /// The clear start, then DRIVER_OK with all features at S + 1 ms and its pass.
    Exchange();

    [[nodiscard]] Script& record() { return record_; }

    /// The host fills the slot in the wait.
    void post(const std::vector<std::uint8_t>& bytes);
    /// A pass that serves this event: its first entries and the clear. The CPU waits
    /// before the first one.
    void open_pass(std::uint32_t event);
    /// CC_STATE and CC_SEQ of the command that is in the slot.
    void read_slot();
    /// The word at this byte of the window, with its right value.
    std::uint64_t read_window(std::uint32_t offset);
    /// Returns the entry that makes the record count.
    std::uint64_t trace(std::uint32_t code, std::uint32_t argument);
    /// TBL_OLDEST and TBL_GEN.
    void read_table();
    std::uint64_t begin();
    /// A write to the settings window. The bank of the device gets it with COMMIT.
    std::uint64_t edit(std::uint32_t offset, std::uint32_t value);
    /// This word of the active bank.
    [[nodiscard]] std::uint32_t word(std::uint32_t offset) const { return bank_.at(offset / 4); }
    /// If a frame holds the old generation, TABLE becomes pending.
    std::uint64_t commit();
    std::uint64_t done(std::uint32_t value);
    /// WDOG_FEED and the end of the pass.
    void end_pass() { record_.end_pass(); }
    /// The CTRL pass that finds the slot empty, if it comes, and the idle pass.
    void settle(bool slot_emptied = true);
    void close() { record_.close(); }

    /// CTRL pass of a command of 4 bytes up to trace record 4.
    void take(std::uint32_t code);
    /// From the table to the end of the pass, for VLAN_ADD 5.
    void execute();

    /// A frame that starts now, and its end `time_ns` later.
    void start_frame(const std::vector<std::uint8_t>& bytes, std::uint64_t time_ns);
    std::uint64_t end_frame(std::uint32_t value);
    /// The host holds an old generation, or ends that.
    void hold(bool on);

    void expect_pass();
    void expect_fail(nic::checks::CheckId check, std::string_view rule, std::uint64_t entry);

  private:
    Script record_;
    std::uint32_t trace_count_ = 0;
    std::vector<std::uint8_t> command_;
    std::uint32_t state_ = 0;
    std::uint32_t number_ = 0;
    std::uint32_t oldest_ = 0;
    std::uint32_t generation_ = 0;
    nic::checks::BankWords bank_;
    nic::checks::BankWords shadow_;
    std::uint32_t frames_ = 0;
    bool frame_open_ = false;
    std::uint64_t frame_end_ns_ = 0;
};

}  // namespace script
