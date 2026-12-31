#pragma once

// A device that answers from a table of words. It knows the bits that a write of 1
// clears, what a CPU start changes, the settings bank with its transactions, the slot of
// the control commands, the states of a queue and the end of a host reset. Everything
// else, such as time, the end of DMA and the levels of the other events, changes only when
// a test says so.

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

    // What the host does. Each of these sets the event of the level that it changes.
    void negotiate(std::uint64_t features);
    void enable_queue(std::uint32_t queue, bool enabled = true);
    void set_driver_ok();
    void request_reset();  // DEV-02: clears DRIVER_OK.
    void set_queue_state(std::uint32_t queue, std::uint32_t state);

    // A queue with chains in flight stays in STOPPING or ABORTING until finish_dma.
    void set_in_flight(std::uint32_t queue) { queue_reg(queue, REG_Q_INFLIGHT) = 1; }
    void finish_dma(std::uint32_t queue);
    [[nodiscard]] std::uint32_t queues() { return (2 * (reg(REG_HW_CAPS) & 0xFFU)) + 1; }
    // How often RESET_DONE was accepted.
    [[nodiscard]] int resets() const { return resets_; }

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
    // writes to the command window, and queue commands without a code in the table.
    [[nodiscard]] const std::vector<Access>& faults() const { return faults_; }

    // A CPU start (DEV-03, DEV-06) with the state structure full of `pattern`, up
    // to the end of the start sequence. Returns false if the CPU stopped before.
    bool start(std::uint8_t pattern = 0xA5);
    // One pass. Without a value, the CPU stopped inside of it.
    std::optional<bool> pass();
    // Passes until one is idle. Returns how many ran a handler.
    int settle();
    // Lets time go on up to `end`, less than 2^31 µs from now. The timer fires, and each
    // pass that runs a handler takes as long as LOP-04 allows. Returns false if the CPU
    // stopped.
    bool run_until(std::uint32_t end);

    // The CPU stops right after this many more accesses took effect.
    void stop_after(std::size_t accesses) { left_ = accesses; }

    // The accesses since the last call.
    std::vector<Access> take_accesses();

    // Calls this after each access took effect. It may set another one.
    using Hook = std::function<void(const Access&)>;
    void after_access(Hook hook) { hook_ = std::move(hook); }
    // Calls this before each pass.
    void before_pass(std::function<void()> hook) { pass_hook_ = std::move(hook); }

    // Performs an access of the firmware. Returns whether the CPU goes on.
    bool access(Access& access);

  private:
    void access_settings(Access& access);
    void access_command(Access& access);
    void control_table(std::uint32_t value);
    void complete(std::uint32_t value);
    void command_queue(const Access& access);
    void leave(std::uint32_t queue, std::uint32_t state);
    void empty_slot();
    void finish_reset(std::uint32_t value);
    void misuse(std::uint32_t bit);

    std::map<std::uint32_t, std::uint32_t> words_;
    Bank active_;
    std::optional<Bank> shadow_;
    bool held_ = false;
    std::vector<std::uint8_t> window_ = std::vector<std::uint8_t>(COMMAND_SIZE, 0xEE);
    std::vector<std::uint32_t> statuses_;
    int resets_ = 0;
    std::vector<Access> faults_;
    std::vector<Access> accesses_;
    std::optional<std::size_t> left_;
    Hook hook_;
    std::function<void()> pass_hook_;
};

// Expected accesses, by register name.
Access reads(std::uint32_t offset, std::uint32_t value);
Access writes(std::uint32_t offset, std::uint32_t value);
Access reads_queue(std::uint32_t queue, std::uint32_t offset, std::uint32_t value);
Access writes_queue(std::uint32_t queue, std::uint32_t offset, std::uint32_t value);
Access writes_settings(std::uint32_t offset, std::uint32_t value);
Access reads_retained(std::uint32_t offset, std::uint32_t value);
Access writes_retained(std::uint32_t offset, std::uint32_t value);

// The bytes of the state structure.
std::string state_bytes();
