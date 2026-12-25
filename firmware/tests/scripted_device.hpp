#pragma once

// A device that answers from a table of words. It knows the bits that a write of 1
// clears, what a CPU start changes, the settings bank with its transactions, and the
// slot of the control commands. Everything else, such as time and the levels of the
// other events, changes only when a test says so.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "interface/registers.h"
#include "interface/settings.h"

// The address of a register.
constexpr std::uint32_t address_of(std::uint32_t offset) { return REGISTER_BASE + offset; }

struct Access {
    char kind = 'R';  // R or W
    std::uint32_t address = 0;
    std::uint32_t value = 0;

    bool operator==(const Access&) const = default;
};

// Shows an access in the message of a failed comparison.
void PrintTo(const Access& access, std::ostream* out);

// The words of one settings bank, by their offsets in interface/settings.h.
using Bank = std::map<std::uint32_t, std::uint32_t>;

class ScriptedDevice {
  public:
    // Values of docs/spec/device-interface.md and behavior.md, primary profile.
    static constexpr std::uint32_t primary = 0x20100104;
    static constexpr std::uint32_t small = 0x02020102;

    explicit ScriptedDevice(std::uint32_t capabilities = primary);
    std::uint32_t& reg(std::uint32_t offset) { return words_[REGISTER_BASE + offset]; }
    std::uint32_t& queue_reg(std::uint32_t queue, std::uint32_t offset) {
        return reg(REG_QUEUE_BASE + (queue * REG_QUEUE_STRIDE) + offset);
    }
    std::uint32_t& retained(std::uint32_t offset) { return words_[RETAINED_BASE + offset]; }

    void set_time(std::uint32_t now) { reg(REG_TIME_US) = now; }
    void raise(std::uint32_t event) { reg(REG_EV_PENDING) |= 1U << event; }
    void raise_queue(std::uint32_t queue);

    // Every listed word of the active bank. The constructor fills them with values that
    // differ, so that a missing or an extra write shows.
    [[nodiscard]] Bank& settings() { return active_; }
    [[nodiscard]] bool is_transaction_open() const { return shadow_.has_value(); }

    // Puts a command into the slot. The bytes behind its end have no defined value.
    void post(std::span<const std::uint8_t> command, bool truncated = false);
    // The status byte of every CC_DONE that the device accepted.
    [[nodiscard]] const std::vector<std::uint32_t>& statuses() const { return statuses_; }

    // From now on a received packet holds the active generation, until release().
    void hold() { held_ = true; }
    void release();

    // Accesses that no test may see: unlisted or unaligned settings and command words,
    // and writes to the command window.
    [[nodiscard]] const std::vector<Access>& faults() const { return faults_; }

    // A CPU start (DEV-03, DEV-06) with the state structure full of `pattern`, up
    // to the end of the start sequence. Returns false if the CPU stopped before.
    bool start(std::uint8_t pattern = 0xA5);
    // One pass. Without a value, the CPU stopped inside of it.
    std::optional<bool> pass();
    // Passes until one is idle. Returns how many ran a handler.
    int settle();

    // The CPU stops right after this many more accesses took effect.
    void stop_after(std::size_t accesses) { left_ = accesses; }

    // The accesses since the last call.
    std::vector<Access> take_accesses();

    // Calls this after each access took effect. It may set another one.
    using Hook = std::function<void(const Access&)>;
    void after_access(Hook hook) { hook_ = std::move(hook); }

    // Performs an access of the firmware. Returns whether the CPU goes on.
    bool access(Access& access);

  private:
    void access_settings(Access& access);
    void access_command(Access& access);
    void control_table(std::uint32_t value);
    void complete(std::uint32_t value);

    std::map<std::uint32_t, std::uint32_t> words_;
    Bank active_;
    std::optional<Bank> shadow_;
    bool held_ = false;
    std::vector<std::uint8_t> window_ = std::vector<std::uint8_t>(COMMAND_SIZE, 0xEE);
    std::vector<std::uint32_t> statuses_;
    std::vector<Access> faults_;
    std::vector<Access> accesses_;
    std::optional<std::size_t> left_;
    Hook hook_;
};

// Expected accesses, by register name.
Access reads(std::uint32_t offset, std::uint32_t value);
Access writes(std::uint32_t offset, std::uint32_t value);
Access reads_queue(std::uint32_t queue, std::uint32_t offset, std::uint32_t value);
Access writes_settings(std::uint32_t offset, std::uint32_t value);
Access reads_retained(std::uint32_t offset, std::uint32_t value);
Access writes_retained(std::uint32_t offset, std::uint32_t value);

// The bytes of the state structure.
std::string state_bytes();
