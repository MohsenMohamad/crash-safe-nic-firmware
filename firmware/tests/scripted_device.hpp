#pragma once

// A device that answers from a table of words. It knows the bits that a write of 1
// clears and what a CPU start changes, and nothing else: time, events and levels
// change only when a test says so.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "interface/registers.h"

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
    std::map<std::uint32_t, std::uint32_t> words_;
    std::vector<Access> accesses_;
    std::optional<std::size_t> left_;
    Hook hook_;
};

// Expected accesses, by register name.
Access reads(std::uint32_t offset, std::uint32_t value);
Access writes(std::uint32_t offset, std::uint32_t value);
Access reads_queue(std::uint32_t queue, std::uint32_t offset, std::uint32_t value);
Access reads_retained(std::uint32_t offset, std::uint32_t value);
Access writes_retained(std::uint32_t offset, std::uint32_t value);

// The bytes of the state structure.
std::string state_bytes();
