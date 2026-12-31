#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iosfwd>
#include <memory>
#include <optional>
#include <span>

#include "interface/observation.hpp"

/// How tests drive the device model. Times are virtual, in ns since power-on.
namespace nic {

/// The parameter sets of docs/spec/behavior.md. Tests and model each hold the
/// numbers themselves.
enum class Profile : std::uint8_t { primary, small };

/// One region of guest memory. Whoever drives the device owns the bytes and keeps them
/// valid. The device writes them only when a DMA operation ends.
struct GuestRegion {
    std::uint64_t address = 0;  ///< Guest address of the first byte.
    std::span<std::byte> bytes;
};

/// The rings of one virtqueue, in guest addresses.
struct RingSetup {
    std::uint64_t descriptors = 0;
    std::uint64_t available = 0;
    std::uint64_t used = 0;
    std::uint16_t size = 0;  ///< A power of two, at most the ring entries of the profile.
    std::uint16_t base = 0;  ///< The *configured base*: the first index to fetch after START.
};

/// Decides how long each DMA operation takes. It is asked once, when the operation starts.
class DmaTiming {
  public:
    static constexpr std::uint64_t DEFAULT_NS = 1'000;
    /// The operation ends only by Stimulus::finish_dma, if ever.
    static constexpr std::uint64_t STUCK = UINT64_MAX;

    DmaTiming() = default;
    DmaTiming(const DmaTiming&) = delete;
    DmaTiming& operator=(const DmaTiming&) = delete;
    DmaTiming(DmaTiming&&) = delete;
    DmaTiming& operator=(DmaTiming&&) = delete;
    virtual ~DmaTiming() = default;

    [[nodiscard]] virtual std::uint64_t latency_ns(std::uint32_t queue, std::uint64_t chain,
                                                   DmaStep step) noexcept = 0;
};

/// The far end of the cable. It gets each frame that the device has sent, at the time at
/// which its last bit has left. It must not call the device from here.
class Wire {
  public:
    Wire() = default;
    Wire(const Wire&) = delete;
    Wire& operator=(const Wire&) = delete;
    Wire(Wire&&) = delete;
    Wire& operator=(Wire&&) = delete;
    virtual ~Wire() = default;

    virtual void sent(std::uint64_t time_ns, std::span<const std::byte> frame) noexcept = 0;
};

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
    /// Without it every operation takes DmaTiming::DEFAULT_NS. Both must outlive the device.
    DmaTiming* timing = nullptr;
    Wire* wire = nullptr;
};

/// What the host, the link and the fault injection do. Each call acts at once.
/// A call that changes a level sets the event bit by DEV-04. An impossible call,
/// such as a queue that does not exist, is recorded as a fault and changes nothing
/// else. So a refused frame gets no number. What such a call returns has no meaning.
///
/// A call that came after stage 1 has a body, so that a device model without it still
/// compiles. The body ends the program.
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
    /// At least 2 bytes, because the queue rejects a shorter chain (RNG-16). A test keeps
    /// such a command and a requested reset apart: no abort would empty the slot.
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

    /// Replaces the memory table. Chains that are fetched from now on use the new one, and
    /// the others keep theirs until they end (VHU-10). A ring stays in the table as long as
    /// its queue is neither DISABLED nor HALTED. Without it the next use of the ring is a
    /// fault, and a notification that is due then counts as reported.
    virtual void set_memory(std::span<const GuestRegion> /*regions*/) { std::abort(); }
    /// Impossible unless the queue is DISABLED or HALTED and not host-enabled. Every ring
    /// lies in one region and is aligned as virtio asks. START uses all values. RESUME
    /// uses all but the base, because the queue keeps its indices.
    virtual void set_ring(std::uint32_t /*queue*/, const RingSetup& /*ring*/) { std::abort(); }
    /// The doorbell of the driver. Legal in every state.
    virtual void ring_doorbell(std::uint32_t /*queue*/) { std::abort(); }
    /// The answer to GET_VRING_BASE by VHU-04. It has no meaning while the queue may still
    /// fetch.
    [[nodiscard]] virtual std::uint16_t next_fetch(std::uint32_t /*queue*/) const { std::abort(); }
    /// What a read of a register would return, by its offset from REGISTER_BASE, counters
    /// included. It takes no time, leaves no entry and changes nothing. A write-only or
    /// unlisted offset returns 0 and is a mistake of the caller.
    [[nodiscard]] virtual std::uint32_t peek(std::uint32_t /*offset*/) const { std::abort(); }

    /// Injection. Ends an operation now, before its time or if it is stuck. Impossible if
    /// it has not begun or is over. An operation that FORCE has fenced can still be ended:
    /// that is the late completion of QUE-04.
    virtual void finish_dma(std::uint64_t /*chain*/, DmaStep /*step*/) { std::abort(); }

    /// Injection. The coalescing timer of the queue is due now, in the order of BEH-01: a
    /// chain that is used at this time counts first. Without a running timer nothing
    /// happens.
    virtual void expire_coalescing(std::uint32_t /*queue*/) { std::abort(); }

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
///  2. before(). A CPU restart here means that the access does not happen. Otherwise
///     everything that before() has made due at t follows, as in 1.
///  3. The access takes effect.
///  4. after(), still at time t. A CPU restart here follows the access. It is
///     also called for a write that restarts the CPU itself.
///  5. Everything that 3 and 4 have made due at t, by BEH-01. The frames that arrive at t
///     come last, also those sent in before() or after().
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

/// Everything that can change in a machine: device, firmware state and virtual time. Guest
/// memory is not part of it, because the caller owns it.
class Snapshot {
  public:
    Snapshot() = default;
    Snapshot(const Snapshot&) = delete;
    Snapshot& operator=(const Snapshot&) = delete;
    Snapshot(Snapshot&&) = delete;
    Snapshot& operator=(Snapshot&&) = delete;
    virtual ~Snapshot() = default;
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
    /// The time of the next event that is already certain, or UINT64_MAX. Nothing happens
    /// before it unless the host acts, so a connection may sleep until then. Now, if a pass
    /// is due.
    [[nodiscard]] virtual std::uint64_t next_due_ns() const { std::abort(); }
    /// Both between two calls of run_pass only, and `restore` with a snapshot of the same
    /// machine. After `restore` the numbers of the record go on, and its times go back.
    [[nodiscard]] virtual std::unique_ptr<Snapshot> save() const { std::abort(); }
    virtual void restore(const Snapshot& /*snapshot*/) { std::abort(); }
    /// Ends the record. Nothing may be called afterwards.
    virtual void close() = 0;
};

/// Writes frames to a pcap file as docs/automation.md, *Packet capture*, describes. In
/// `adapter/`. The stream must outlive the result.
class Capture : public Wire {
  public:
    /// A frame that the device receives, at the time of its arrival.
    virtual void received(std::uint64_t time_ns, std::span<const std::byte> frame) noexcept = 0;
};
[[nodiscard]] std::unique_ptr<Capture> make_capture(std::ostream& file);

/// The guest clock of BEH-05. It drives a machine by a clock that the caller reads.
class GuestClock {
  public:
    GuestClock() = default;
    GuestClock(const GuestClock&) = delete;
    GuestClock& operator=(const GuestClock&) = delete;
    GuestClock(GuestClock&&) = delete;
    GuestClock& operator=(GuestClock&&) = delete;
    virtual ~GuestClock() = default;

    /// Brings the machine up to the monotonic time `now_ns`. Returns the time in ns that
    /// was cut from a lag above 100 ms, 0 in normal operation.
    virtual std::uint64_t follow(std::uint64_t now_ns) = 0;
    /// The monotonic time at which `follow` is needed next if the host does nothing.
    [[nodiscard]] virtual std::uint64_t wake_ns() const = 0;
};

/// `now_ns` is the monotonic time that belongs to the present virtual time of the machine.
/// The machine must outlive the clock. In `adapter/`.
[[nodiscard]] std::unique_ptr<GuestClock> make_guest_clock(Machine& machine, std::uint64_t now_ns);

/// Both are powered on when they are returned: the record holds the first
/// cpu_start, and no access has happened. The references must outlive the result.
/// make_device needs no firmware at link time. The firmware has one state
/// structure, so only one Machine may exist at a time.
[[nodiscard]] std::unique_ptr<Device> make_device(Profile profile, const PowerOn& options,
                                                  Observer& observer);
[[nodiscard]] std::unique_ptr<Machine> make_machine(Profile profile, const PowerOn& options,
                                                    Observer& observer, Scheduler& scheduler);

}  // namespace nic
