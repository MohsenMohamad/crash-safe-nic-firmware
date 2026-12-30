# Stage 3: device model and adapter

Add the queues to the merged device model, and connect it to Linux. Read the [common
rules](README.md) first. The frozen expectations of a part are merged before you start it.

## Scope

- [What exists in stage 3](../plan.md#what-exists-in-stage-3), for both profiles. Anything of a later part or stage stays a recorded fault. In part 1 this includes a STOP or ABORT in RUN or ERROR. Every illegal command is refused, as QUE-02 says.
- Part 1: RNG-01 to 06, RNG-10 to 16, DEV-07 to 12, QUE-01 to 03, 05 and 06, BEH-01 to 06, RST-02, VHU-01 to 07, 09 and 10, the START command.
- Part 2: the other queue commands and states, QUE-04, 07, 08 and 09, SYS-05 and 06, HIF-04, COA-05 with the coalescing settings taken as 0.
- Part 3: COA-01 to 05, TBL-02, `save` and `restore`, the packet capture.
- [Chains and DMA](../spec/device-interface.md#chains-and-dma), [queue states](../spec/device-interface.md#queue-states), [races](../spec/device-interface.md#races), [vhost-user mapping](../spec/host-interface.md#vhost-user-mapping).

## Deliver, in this order

| Part | Pull request | Content |
| ---: | --- | --- |
| 1 | a | Guest memory, rings and their validation in the device model, with `set_memory`, `set_ring`, `ring_doorbell`, `next_fetch` and `peek`. The device model uses the ring code of `adapter/`, so there is one copy of it. What its headers declare today keeps its name and meaning, because tests use it |
| 1 | b | DMA operations, return of a chain, delivery of received frames, limiter, wire, counters, START, RESET_DONE, illegal queue commands with `refused` and the race that explains them, `DmaTiming`, `Wire`, `finish_dma` |
| 1 | c | `make_guest_clock`, `next_due_ns` and the process `adapter/nic_device` |
| 2 | a | STOP, ABORT, FORCE, RESUME, RELEASE |
| 3 | a | Coalescing with `expire_coalescing` |
| 3 | b | `save`, `restore` and `make_capture` with the option `--capture` |

`NIC_PART` of `model`, `machine` and `adapter` rises with the pull request that completes a
part. Your pull requests are merged before the firmware of the same part. The merged
firmware runs on your model without a change.

## Exact behavior

Latency 1 µs, 10,000,000 kbit/s and 1,518 bytes unless the row says otherwise. Times in ns.

| Case | Result |
| --- | --- |
| A doorbell at 0 for one TX chain, full bucket | Data is read at 1,000. The frame has left at 2,215. Element and index are visible at 3,215, and one notification follows |
| Two TX chains at 0, data latency 200,000 and 1,000 | The frames have left at 201,215 and 202,430. The chains are returned at 202,215 and 203,430 |
| Three TX chains at START, Q_RATE 9,765, Q_BURST 3,036 | Two are fetched at once. The third is fetched 1,243,626 later. Q_THROTTLED reads 1 until then, also after a clear |
| A received frame, end of classification at 0 | The bytes are visible at 1,000, element and index at 2,000. Its generation is held until 2,000 |
| Two received frames at 0. Element of the first takes 200,000, everything else 1,000 | Both used indices are visible at 201,000, 1 before 2 |
| Eight TX chains in flight, the ninth is malformed, a doorbell | RUN until the first chain ends. Then ERROR, and the other seven are returned |
| TX chain with 5,012 readable bytes, empty bucket | Fetched at once, TX_LENGTH, no operation for data, used length 0 |
| STOP with nothing in flight | The next read of Q_STATE gives HALTED |
| ABORT of the control queue with a command in the slot | HALTED at once, CC_STATE 0, CTRL is set. `next_fetch` is the index of this command |
| ABORT while a TX frame is on the wire | The frame leaves. Then TX_DISCARD rises by 1 and the queue is HALTED |
| FORCE with an operation that never ended, then `finish_dma` for it after a new START | A `dma_end` with NO_EFFECT, and nothing else |
| ABORT and FORCE with three TX chains in flight at next index 7. The frame of the first has left, and its used element never ends. Then RESUME | `next_fetch` is 4 when the queue is HALTED. RESUME fetches the same three chains, and three frames leave, that of the first for the second time. TX fetched counts six, TX_DISCARD three |
| The link goes down and up again between RESET_REQ and DRIVER_OK | No notification until DRIVER_OK rises, then one |
| RELEASE, then START without a new `set_ring` | The next index is the base of the last `set_ring`, and the used index is read from the ring |

## The process `nic_device`

- `adapter/nic_device <socket> <record>` takes the place of `fixed_device`: the same command line and the same end on SIGTERM. Its [record](../automation.md#record-of-the-device-process) has the lines of `fixed_device`, with a status for each command and the number of chains of each queue. `fixed_device` does not change.
- It runs the machine with the native firmware in one thread, under the guest clock. It sleeps until a message, a doorbell or `wake_ns`.
- The far end of the wire is the ARP and ping peer of stage 0. Its answers arrive as received frames.
- VHU-02 waits for the firmware. VHU-05 requests a reset at the first start of a guest, although nothing ran before. DRIVER_OK rises after it (VHU-06).
- The base of a queue comes from SET_VRING_BASE and survives RELEASE.
- Until stage 5 the end of the connection switches every queue off and is recorded. From part 2 on the firmware then stops them. No second connection is served.

QEMU 10.2 sends all enables, each with a reply, and hands over the real call descriptors
afterwards. This is the reason for VHU-09.

## Points that follow from the rules

- Everything that changes is in one object that can be copied. That includes operations in flight, buckets, the wire and fenced operations. Guest memory is not included.
- One instant can end several operations. Apply all completions of a time, then let the wire choose and the queues look.
- The used index at START comes from the used ring. It may differ from the base.
- Bytes that a DMA operation writes are recorded and visible at its end, not before.
- An RX queue reads nothing at a doorbell, at START or at RESUME.
- The host can write its rings at any time. Read each field once and use the copy.
- Sizes and indices of the host are 16-bit and wrap. Addresses are 64-bit and can overflow.

Free choices: everything inside `model/` and `adapter/`, the order of record entries of one
time that do not belong to one chain, and the bytes of a frame that is never delivered.

## Stop and ask

If two sentences of the specification give a chain two results, or if QEMU sends a message
that the mapping does not cover.

## Checked by

`gcc`, `clang` and `sanitize`. Tests of your own go to `model/tests`, also those of the
adapter. Before you hand over part 1, boot the guest with `nic_device` once if the
firmware of part 1 exists by then. If not, say that it did not run. Do not run `directed` or
`stage 3`: qualification does, and reports a failure as rule, stimulus, expected and actual
result.
