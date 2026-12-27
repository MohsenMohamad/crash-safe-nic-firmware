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

    // Rings and DMA, from stage 3 on. Chains count from 0 over all queues, in the order
    // of their fetch. `guest` holds the number of the chain where the table says so.
    //                                             address        value          guest
    available_index [[maybe_unused]],  //          queue          index read     -
    fetch [[maybe_unused]],            //          queue          head           chain
    dma_begin [[maybe_unused]],        //          queue          DmaStep        chain
    dma_end [[maybe_unused]],          //          queue          DmaStep, + NO_EFFECT   chain
    guest_write [[maybe_unused]],      //          queue          bytes          guest address
    used_element [[maybe_unused]],     //          queue          slot           chain
    used_index [[maybe_unused]],       //          queue          new index      chain
    available_flags [[maybe_unused]],  //          queue          flags read     -
    notify [[maybe_unused]],           //          queue          -              -
    config_notify [[maybe_unused]],    //          -              -              -
    frame_sent [[maybe_unused]],       //          queue          frame bytes    chain
    frame_end [[maybe_unused]],        //          frame number   virtqueue, or DROP_BASE + k
    discard [[maybe_unused]],          //          queue          -              chain
    refused [[maybe_unused]],          //          Q_CMD address  11 for R11, 13 for R13, 0
};

/// The DMA operations of a chain, in the order of docs/spec/device-interface.md, *Chains
/// and DMA*. Each happens at most once in a chain, so chain and step name an operation.
enum class DmaStep : std::uint8_t {
    data,     ///< The bytes of the frame with its header, or of the command.
    status,   ///< The status byte of a command.
    element,  ///< The used element.
    index,    ///< The used index.
};

/// Added to the value of `dma_end` if the operation had no effect: an element or an index
/// that ends in ABORTING, and every operation that ends after FORCE (QUE-04). The end of
/// data or status in ABORTING has its effect, so it goes without, also if data was read.
inline constexpr std::uint32_t NO_EFFECT = 0x100;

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
/// Q_INFLIGHT, Q_BYTES, Q_THROTTLED, Q_AGE_US and the counters get no `level`, because
/// the entries of stage 3 tell when they change. Stimulus::peek reads them. Q_STATE,
/// Q_HOST, Q_ERR and HOST_STATE do get one.
///
/// Every write to guest memory has a `guest_write` for each range without a gap, at the
/// time at which the host can see it. The memory then holds the new bytes, so an
/// observer may read them. `used_element` and `used_index` follow their `guest_write`.
/// `available_index`, `used_index` and `available_flags` stand for the call of the order
/// function of VHU-07. A `classify_end` that names a queue pair is followed by one
/// `frame_end` for the same frame, at once or when its chain ends. `refused` follows the
/// `write` of an illegal queue command and names the race that explains it, 0 for none.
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
    std::uint64_t guest = 0;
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
