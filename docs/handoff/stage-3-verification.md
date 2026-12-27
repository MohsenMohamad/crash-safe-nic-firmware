# Stage 3: verification

Freeze what each part of stage 3 must do before its firmware and device model exist. Read
the [common rules](README.md) first, and [stage 2](stage-2-verification.md) for the form of a
freeze. Extended rows run too, but only core rows close the gate.

## Scope

| Part | Witnesses |
| ---: | --- |
| 1 | W-RNG-01 to 30, 32, 34 and 35, W-CTL-24, W-SET-03 to 07, 15, 16 and 20, W-QUE-01, W-VHU-14, 15, 17 and 18, W-GST-07, W-CPU-21, W-LOP-19, W-RAC-20 for START |
| 2 | W-RNG-31 and 33, W-SET-10, W-QUE-02 to 07, 09, 12, 13, 14, 16 and 20 to 22, W-RAC-01 to 04, 06, 10, 11, 13, 14 and 18 to 21, W-RST-01 to 03, 06 to 09 and 11, W-LOP-10 and 12, W-CPU-12 |
| 3 | W-COA-01 to 11, W-RAC-05 and 16, W-SET-08, W-RST-04. INV-1 to INV-3 for the explorer |

A defect belongs to the part of its trigger. Rows of [the mutation
run](../verification/detectors.md#rows-that-the-mutation-run-replaces) get no patch.

Not in scope: pause and resume, a lost connection, link changes in the guest, events and
fault counters, CPU restarts in the middle of an operation.

## Before the freeze of part 2

A separate role answers the [second reading](stage-3-second-reading.md). Do not read its
branch, and do not tell it anything. Finish your expected results for the race rows first and
hand them over as a file. The contract role compares both. Freeze after the specification has
settled each difference.

## Rows to add first

| ID | Set | Stage | Rules | Stimulus | Expected | Neighbor |
| --- | --- | --- | --- | --- | --- | --- |
| W-RNG-34 | C | 3 | DEV-10, DEV-12, RNG-02 | Two RX frames of 64 bytes, classification ends at 0. The element of the first takes 200, every other operation 1 (L2) | Both used indices become visible at 201, 1 before 2. No byte of the used ring changes before. Q_INFLIGHT 2, then 0 | Every operation 1: both at 2 |
| W-RNG-35 | E | 3 | DEV-11, RNG-11 | 8 TX chains in flight, chain 9 has head 256, doorbell | RUN until the first chain ends. Then ERROR with cause 2, and used index +8 | 7 in flight: ERROR at the doorbell |
| W-QUE-21 | C | 3 | QRC-06, QRC-05 | rx0 sticks. The host wants RUN | The pass with FORCE reads Q_STATE again and writes RESUME | Host-enable 0: FORCE is the only command of the pass |
| W-QUE-22 | E | 3 | QRC-05, CCX-05 | A sweep reads Q_AGE_US 20,001 of virtqueue 1 | STOP in the pass of this sweep | 20,000: no command |
| W-RST-11 | C | 3 | RST-05, HRS-01 | All 9 queues have a stuck chain. Every event is raised again after each clear. A frame starts its classification of 200 just before the COMMIT of the defaults | RESET_DONE after the frame has ended, and before 40 ms | W-RST-06 |
| W-RAC-18 | C | 3 | QRC-01 | R14. Virtqueue 0 is STOPPING with a chain that ends at 5,000. The host enables it again 1 before the end, then 1 after it | RESUME once in both orders, no ABORT | No enable: HALTED |
| W-RAC-19 | C | 3 | BEH-03, QUE-06, DEV-07 | R15, DMA latency 200. The classification ends 0.1 before and 0.1 after the access of STOP. The same with ABORT and with RESET_REQ | Before: a chain is fetched, and the frame counts as delivered, as DISCARD, and as DISCARD again, because ABORT follows. After: QUEUE, and no chain is fetched | The queue stays in RUN: delivered twice |
| W-RAC-20 | C | 3 | QUE-03 | R16. Doorbell 0.1 before and 0.1 after the access of START, the same with RESUME | The chain is fetched exactly once | No doorbell at all: fetched once |
| W-RAC-21 | E | 3 | QUE-07, QUE-09, RST-04 | R6. ABORT of the control queue while the write of the status byte is in flight, in a reset and in a recovery | The byte becomes visible, the used index does not move. Recovery: the same chain is fetched again and completes once. Reset: never | ABORT after the used index: the chain is returned |
| W-VHU-17 | C | 3 | VHU-09 | A queue that is host-enabled gets a new call descriptor. The test is the front-end at the socket of `nic_device` | The new descriptor is signalled once, the old one is not | Queue not host-enabled: no signal |
| W-VHU-18 | C | 3 | VHU-10 | A chain is in flight. `set_memory` maps the same guest addresses to other bytes. Then a second chain (L2) | The first chain changes the old bytes only, the second the new ones only | No chain in flight |
| W-VHU-19 | C | 5 | VHU-11, HIF-04 | Every queue is stopped by a pause. The link goes down, then the pause ends | No message during the pause. One notification after the first enable | Link down while one queue is enabled: at once |
| W-CPU-21 | C | 3 | LNK-01, SYS-02, DEV-06 | The link goes down between the CPU restart and the first LINK pass, once with its own LINK event lost | HOST_STATUS 0 after the first LINK pass | Link unchanged: HOST_STATUS stays 1 |
| W-LOP-19 | C | 3 | LOP-05, DEV-04 | Each pair of events other than TIMER is lost at the same moment | Both are served within 15 ms | One lost: W-LOP-14 |

W-RNG-04 and three more rows change, with the cause *decisions 64 and 66* or QRC-06:

| Row | New |
| --- | --- |
| W-RNG-04 | The index becomes visible no earlier than the element, both at 200 |
| W-RNG-25 | 1.215 per frame, because a frame takes whole nanoseconds |
| W-QUE-02 to 04 | The operation that sticks is the write of the used index, so its release and the end of the chain are one moment |
| W-RAC-02, W-RST-06 | FORCE and RELEASE of a queue belong to one pass |

`trace.csv` gets the new rows at the rules they name. The core set grows by 11 witnesses. The
self-test that counts them, the plan and the README follow. The defects keep their number.

## Deliver, for each part

1. The rows above in the first part, then a freeze commit in `docs/verification/stage-3.md`: literal rings, bytes, times and entries, the allowed freedom, the neighbor, and the table of the limits of every stimulus.
2. The reference model: validation of a ring, life of a chain, counters. In part 2 the reconciler table and the reset, in part 3 the coalescing.
3. The checks CHK-RING, CHK-CHAIN, CHK-DMA, CHK-COUNT, CHK-QUEUE and CHK-RATE in part 1, CHK-DRAIN and CHK-TIME for deadlines in part 2, CHK-NOTIFY in part 3. The bins X-02, X-04 to X-09 and X-14 as far as restarts are not needed.
4. The rows in `tests/directed`. `NIC_PART` decides what runs and what is `NOT_RUN`.
5. In part 1 the guest test with `nic_device`, next to the one with `fixed_device`. In part 2 the reload, in part 3 the packet capture.
6. In part 3 the interface for the explorer: how it asks for INV-1 to INV-3.
7. `docs/debugging.md` with its commands in `selftest`, and the shrunk failure of the plan, once random host and qualification have one.
8. In part 2 the timeline tool: the field `guest` of an entry, and a sentence for each new kind instead of its name. A record without the field stays readable. The random host writes the field in part 2, after the tool can read it.
9. In parts 1 and 2 recordings for the job `rv32` that reach the longest passes of the [table](../spec/firmware.md#deadlines-in-numbers): nine START in one QUEUE pass, and nine FORCE and nine RELEASE with the reset step in one QUEUE, one HOST and one TIMER pass, the last one with a sweep. CHK-COST judges only what is recorded. `NIC_PART` of the firmware and the device model decides which of them run.

## Rules for the checks

- Bytes are compared in guest memory at the time of a `guest_write`. A copy of all buffers from before shows a write that has no entry.
- `dma_end` with NO_EFFECT is the trigger of a late completion. A row about a late completion without this entry has not run.
- The time of a chain follows from its latencies alone. A test gives them, so every visible time is a literal.
- CHK-QUEUE keeps what the firmware read last, and judges `refused` by it. The value in the entry is a claim of the model.
- CHK-COUNT reads counters with `peek` at quiescent points and after each chain.
- Between a time and an access of the firmware the test chooses the order. Where two events have one time, BEH-01 does.

## Freedoms that a check must accept

- a TX or control chain that is seen before its doorbell
- the order of queues within a pass, and of the reads within a call
- when the trace record of a command is written within its pass
- entries of one time that belong to different chains, in any order
- one extra pass after every change that the firmware caused itself

## Bounds

The [deadlines](../spec/firmware.md#deadlines-in-numbers), with 3.4 ms for a wait, and:

| Case | Arithmetic |
| --- | --- |
| Third frame at START | 12,144,000,000 / 9,765 = 1,243,625.2, so 1,243,626 ns |
| Wire | 8,000,000 · 1,518 / 10,000,000 = 1,214.4, so 1,215 ns. 64 bytes: 51.2, so 52 ns. 14 bytes at 1,000,000: 112 ns |
| Held generation | Classification 200, data 200, return 200: at most 600 µs |
| Reset at its longest | 20 + 4 · 3.4 + 0.2 = 33.8 ms |
| Control queue recovered | 70 + 7 · 3.4 + 1.0 = 94.8 ms |

## Checked by

As in [stage 2](stage-2-verification.md#checked-by), for each part.
