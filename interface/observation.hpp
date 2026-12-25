#pragma once

#include <cstdint>

namespace nic {

/// What happened at the device boundary. The columns say what `address` and
/// `value` hold. A field without an entry is 0.
enum class Observed : std::uint8_t {
    // Firmware side           address          value
    cpu_start,   //            -                START_CAUSE
    pass_begin,  //            -                -
    pass_end,    //            -                -
    wait_begin,  //            -                -
    wait_end,    //            -                -
    read,        //            address          value read
    write,       //            address          value written
    // Device and host side
    level,    //               register         new value, not changed by a write
    pending,  //               pending register bits set, also if set before, and by injection
    lost,     //               pending register bits that a lost event left out
    // The run itself
    fault,   //                address          -
    closed,  //                -                -

    // Receive path and host, from stage 2 on. The attribute lets a switch of stage 1
    // leave them out.
    //                                           address        value
    classify_begin [[maybe_unused]],  //         frame number   TBL_GEN that the frame holds
    classify_end [[maybe_unused]],    //         frame number   queue pair, or DROP_BASE + k
    config_read [[maybe_unused]],     //         offset         word of the configuration space
};

/// A `classify_end` with a value of DROP_BASE + k is a drop. k is the number of its
/// reason in the table of counters, such as 4 for MODE.
inline constexpr std::uint32_t DROP_BASE = 0x100;

/// One entry of the record. The record can be checked for gaps:
///  - `number` counts from 0 without a gap.
///  - Two accesses that follow each other in a pass are exactly 100 ns apart.
///  - Each pass_begin is followed by a pass_end, or by the cpu_start that cut it
///    off. The same holds for wait_begin and wait_end.
///  - The last entry is `closed`. Without it the record is incomplete.
/// `level` covers every register except TIME_US and TIME_S, also TIMER_ON when the
/// timer fires. A change that a firmware write causes gets no `level`, but the event
/// bits that it sets get their `pending`: CC_DONE changes CC_STATE and sets CTRL,
/// and COMMIT changes TBL_GEN. `level` is due when the end of a frame moves
/// TBL_OLDEST, and when post_command changes CC_STATE and CC_SEQ. `cpu_start` stands
/// for all effects of DEV-03 and DEV-06, which get no entries of their own. The start
/// sequence is not a pass and has no marks.
///
/// A change of a queue has one `pending` or `lost` entry, on QUEUE_PENDING. The bit
/// of QUEUE in EV_PENDING follows from it and gets none. The entries of one change
/// are at one time, and their order is free.
///
/// `fault` is an illegal use of the device or of this interface, and fails the test.
/// An illegal access is recorded like any other, a read with value 0, and the `fault`
/// with the same address follows it. The `fault` of an impossible call has address 0.
struct Observation {
    std::uint64_t number = 0;
    std::uint64_t time_ns = 0;
    std::uint32_t address = 0;
    std::uint32_t value = 0;
    Observed kind = Observed::closed;
};

/// Receives every entry at once. It cannot influence the run.
class Observer {
  public:
    Observer() = default;
    Observer(const Observer&) = delete;
    Observer& operator=(const Observer&) = delete;
    Observer(Observer&&) = delete;
    Observer& operator=(Observer&&) = delete;
    virtual ~Observer() = default;

    virtual void observe(const Observation& entry) noexcept = 0;
};

}  // namespace nic
