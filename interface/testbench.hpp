#pragma once

#include <cstdint>
#include <cstdlib>
#include <memory>
#include <optional>
#include <span>

#include "interface/observation.hpp"

/// How tests drive the device model. Times are virtual, in ns since power-on.
namespace nic {

/// The parameter sets of docs/spec/behavior.md. Tests and model each hold the
/// numbers themselves.
enum class Profile : std::uint8_t { primary, small };

struct PowerOn {
    std::uint32_t time_us = 0;                      ///< First value of TIME_US. TIME_S starts at 0.
    std::optional<std::uint32_t> hw_id;             ///< Replaces HW_ID.
    std::optional<std::uint8_t> interface_version;  ///< Replaces the version in HW_CAPS.
    std::uint64_t retained_seed = 0;                ///< Contents of the retained RAM.
    std::uint8_t state_fill = 0xA5;  ///< Overwrites the state structure before each CPU start.
    /// Replaces HW_CAPS as it is read. The device keeps the sizes of its profile.
    /// Not together with interface_version: that is recorded as a fault right behind the
    /// first cpu_start.
    std::optional<std::uint32_t> hw_caps = std::nullopt;
    std::uint32_t tbl_gen = 0;  ///< First value of TBL_GEN.
    std::uint32_t cc_seq = 0;   ///< First value of CC_SEQ. The first command gets the next one.
};

/// What the host, the link and the fault injection do. Each call acts at once.
/// A call that changes a level sets the event bit by DEV-04. An impossible call,
/// such as a queue that does not exist, is recorded as a fault and changes nothing
/// else. So a refused frame gets no number. What such a call returns has no meaning.
///
/// receive, read_config and active_word belong to stage 2. They have a body so that a
/// device model of stage 1 still compiles, and end the program there.
class Stimulus {
  public:
    Stimulus() = default;
    Stimulus(const Stimulus&) = delete;
    Stimulus& operator=(const Stimulus&) = delete;
    Stimulus(Stimulus&&) = delete;
    Stimulus& operator=(Stimulus&&) = delete;
    virtual ~Stimulus() = default;

    [[nodiscard]] virtual std::uint64_t now_ns() const = 0;

    /// `rate_kbit` is ignored while the link is down. Below 1,000,000 the
    /// specification promises nothing. The device accepts it all the same.
    virtual void set_link(bool up, std::uint32_t rate_kbit) = 0;
    virtual void set_host_enable(std::uint32_t queue, bool enabled) = 0;
    /// Impossible while a reset is requested or DRIVER_OK is set.
    virtual void set_driver_ok(std::uint64_t negotiated_features) = 0;
    virtual void request_reset() = 0;
    /// Fills the control command slot, which must be empty: class, command, data.
    /// At least 2 bytes, because the queue rejects a shorter chain (RNG-16).
    virtual void post_command(std::span<const std::uint8_t> bytes) = 0;
    /// Fills the mailbox request slot, which must be empty. 20 to 256 bytes.
    virtual void post_request(std::span<const std::uint8_t> bytes) = 0;

    /// A frame of up to 65,535 bytes arrives at `arrival_ns`, which is not in the past.
    /// Classification starts then and ends `classify_ns` later, 0 included. Returns the
    /// number of the frame. Frames count from 0 in the order of the calls.
    ///
    /// BEH-01 gives the order at one time. First come the ends of the frames that
    /// started earlier, then the firmware access, then the arrivals, each group in the
    /// order of the calls. A frame with `classify_ns` 0 ends right after its start,
    /// before the next frame starts.
    virtual std::uint64_t receive(std::span<const std::uint8_t> /*bytes*/,
                                  std::uint64_t /*arrival_ns*/, std::uint64_t /*classify_ns*/) {
        std::abort();
    }
    /// The host reads the configuration space, 24 bytes at one instant. The record gets
    /// six `config_read` entries, the lowest offset first.
    virtual void read_config() { std::abort(); }
    /// A word of the active settings bank, by its offset in interface/settings.h. It
    /// takes no time and leaves no entry. An offset that the profile does not list
    /// returns 0, also without an entry, and is a mistake of the caller.
    [[nodiscard]] virtual std::uint32_t active_word(std::uint32_t /*offset*/) const {
        std::abort();
    }

    /// Injection. As long as it is on, TBL_OLDEST reads one less than the oldest
    /// generation that a frame holds, or than TBL_GEN if none does. Impossible to
    /// switch on while a transaction is open. A real device gets there only by COMMIT,
    /// so a test does not switch it on between a read of TBL_OLDEST and BEGIN.
    virtual void hold_old_generation(bool on) = 0;
    /// Injection. Sets bits of ERR_STICKY.
    virtual void set_misuse(std::uint32_t bits) = 0;
    /// Injection. Sets a pending bit, as if the level had changed and changed
    /// back. The record gets the `pending` entry and no `level`. QUEUE is raised
    /// through one of its queues.
    virtual void raise_event(std::uint32_t event) = 0;
    virtual void raise_queue(std::uint32_t queue) = 0;
    /// Injection. The next change that would set the bit of this event leaves it
    /// as it is, once. For QUEUE this is the next bit of QUEUE_PENDING. A change
    /// whose bit is already set counts too. A second call before that change adds
    /// nothing. The two raise functions and a CPU start are not affected.
    virtual void lose_next(std::uint32_t event) = 0;
    /// Injection. Restarts the CPU with this START_CAUSE, 1 to 3. Cause 0 is a
    /// power-on. It takes no time.
    virtual void restart_cpu(std::uint32_t cause) = 0;
};

struct Access {
    std::uint32_t address = 0;
    std::uint32_t value = 0;  ///< For a read valid in Scheduler::after only.
    bool write = false;
};

/// Is asked around every firmware access, so that a test can place an event
/// between any two. For an access at time t the order is:
///  1. Everything that is due up to t, by BEH-01, except frames that arrive at t.
///  2. before(). A CPU restart here means that the access does not happen.
///  3. The access takes effect.
///  4. after(), still at time t. A CPU restart here follows the access. It is
///     also called for a write that restarts the CPU itself.
///  5. Frames that arrive at t, also those sent in before() or after().
///  6. Time moves to t + 100 ns, also if the CPU has restarted.
/// A test therefore writes `[x → y]` as after(x) or as before(y).
class Scheduler {
  public:
    Scheduler() = default;
    Scheduler(const Scheduler&) = delete;
    Scheduler& operator=(const Scheduler&) = delete;
    Scheduler(Scheduler&&) = delete;
    Scheduler& operator=(Scheduler&&) = delete;
    virtual ~Scheduler() = default;

    virtual void before(const Access& access, Stimulus& stimulus) noexcept = 0;
    virtual void after(const Access& access, Stimulus& stimulus) noexcept = 0;
};

/// The device without firmware. The test plays the CPU. Each access takes 100 ns.
class Device : public Stimulus {
  public:
    [[nodiscard]] virtual std::uint32_t read(std::uint32_t address) = 0;
    virtual void write(std::uint32_t address, std::uint32_t value) = 0;
    /// Moves time to `time_ns`. What is due exactly then is not applied yet, so
    /// a stimulus at this time comes first, as BEH-01 says for the host.
    virtual void run_until(std::uint64_t time_ns) = 0;
    /// Ends the record. Nothing may be called afterwards.
    virtual void close() = 0;
};

/// The device with the firmware of the native build.
class Machine : public Stimulus {
  public:
    /// Runs the start sequence if the CPU has just started, otherwise one pass.
    /// If the CPU waits, time first moves to the event that ends the wait. A CPU
    /// restart ends the call.
    virtual void run_pass() = 0;
    /// Runs until `time_ns` is reached and no pass is open. The last pass may end
    /// later. If the CPU waits, time stops exactly there, as in Device::run_until.
    virtual void run_until(std::uint64_t time_ns) = 0;
    /// Ends the record. Nothing may be called afterwards.
    virtual void close() = 0;
};

/// Both are powered on when they are returned: the record holds the first
/// cpu_start, and no access has happened. The references must outlive the result.
/// make_device needs no firmware at link time. The firmware has one state
/// structure, so only one Machine may exist at a time.
[[nodiscard]] std::unique_ptr<Device> make_device(Profile profile, const PowerOn& options,
                                                  Observer& observer);
[[nodiscard]] std::unique_ptr<Machine> make_machine(Profile profile, const PowerOn& options,
                                                    Observer& observer, Scheduler& scheduler);

}  // namespace nic
