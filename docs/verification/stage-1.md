# Stage 1: frozen expectations

Literal stimuli and expected entries for the rows of [stage
1](../handoff/stage-1-verification.md#scope), worked out by hand from the
[specification](../spec/README.md) before any firmware or device model existed.
The rows themselves are in [witnesses](witnesses.md) and
[detectors](detectors.md). A later change of a value names its cause and a rule.

The values that follow from [LOP-02 and LOP-04](../spec/firmware.md#loop) changed on
2026-12-26. Decisions [51 and 57](../decisions.md) are the cause: every 4th run rotates
instead of every 16th, and a pass has a limit of 100 µs with its computing time. Until the
firmware follows, the checks can also expect the old rotation ([decision
59](../decisions.md)). Its numbers are then those for 16 in place of 4.

## Notation

- `S` is the start time, the first TIME_US value that a start sequence reads. `Pn` is the pass time of handler run `n`. Runs count from 1 after each CPU start and leave out idle passes.
- An entry is `register = value` for a read and `register := value` for a write.
- `after(x)` and `before(x)` are the points of the test scheduler around access `x`.
- All rows use the primary profile unless they say otherwise. *Idle* means that the CPU waits.

## Values

| Item | Value | From |
| --- | --- | --- |
| HW_ID | `0x4E494331` | [Global registers](../spec/device-interface.md#global-registers) |
| HW_CAPS primary, small | `0x20100104`, `0x02020102` | `P`, version 1, unicast, multicast entries: 4, 1, 16, 32 and 2, 1, 2, 2 |
| FEAT_OFFER low | `0x00CF0020` | Bits 5, 16 to 19, 22, 23: `0x20 + 0xF0000 + 0xC00000` |
| FEAT_OFFER high | `0x10200001` | Bits 32, 53, 60 are bits 0, 21, 28 here |
| All queues, primary, small | `0x1FF`, `0x01F` | 9 and 5 virtqueues |
| Pending bits after a CPU start | EV_PENDING `0xDF`, QUEUE_PENDING all queues | DEV-06: all but TIMER, `0xFF - 0x20` |
| LINK_RATE primary, small | 10,000,000, 1,000,000 | [Parameters](../spec/behavior.md#parameters) |
| Trace header | `0x40030FF8` magic `0x54524143`, `0x40030FFC` count | [Retained RAM](../spec/management.md#retained-ram-layout) |
| Trace record `i`, counted from 0 | `0x40031000 + 8 · (i mod 256)` | The last 256 records stay |

A trace record is two words, time and `code + queue · 2^8 + argument · 2^16`:

| Record | Bytes 4 to 7 | Second word |
| --- | --- | --- |
| Start, cause 0, 1, 2 | `01 ff 00 00`, `01 ff 01 00`, `01 ff 02 00` | `0x0000FF01`, `0x0001FF01`, `0x0002FF01` |
| FATAL, HOST, LINK served | `02 ff 00 00`, `02 ff 01 00`, `02 ff 07 00` | `0x0000FF02`, `0x0001FF02`, `0x0007FF02` |

The example of the specification checks the layout: 25,000 = `0x61A8`, so START on
queue 1 is the words `0x000061A8`, `0x00010103` and the bytes `a8 61 00 00 03 01 01 00`.

## Bounds

| Bound | Arithmetic |
| --- | --- |
| Longest pass | 256 accesses · 100 ns = 25.6 µs of virtual time. 100 µs with computing time |
| LOP-02 | Rotating runs are 4, 8, 12, … Of `k` events that are always pending each gets every `k`-th one: 4 · `k` runs. 8 events: 32, 7: 28, 3: 12, 2: 8 |
| 3.3 ms | The bit is set in run `r` and served in run `r + 32`: less than 33 passes · 100 µs |
| 0.85 ms | The same in virtual time: 33 · 256 accesses · 0.1 µs = 844.8 µs |
| 15 ms | Loss right after a sweep read the level: 10,000 µs to the next sweep, then the rest of the sweep pass and the clear of the next one, 2 · 25.6 µs. At most 10,051.2 µs in an idle system. With computing time and all events pending: 10 + 3.3 ms until the sweep, and its pass, 13.4 ms |
| Feeding | Age 49,999 µs feeds, 50,000 µs does not |
| 155 ms | First sweep at `L`, next due and lost at t0 = `S` + 20,000 µs. `L` lies between `S` + 10,000 and one pass later. The last feed belongs to a pass whose time is below `L` + 50,000, and passes follow each other without a gap. So it lies within 51.2 µs of `S` + 60,000, and the restart is at t0 + 140,000 ± 51.2 µs. With computing time the last feed is at most 50.1 ms after the last sweep, and the lost event was due at least 6.7 ms after this sweep: 50.1 + 100 − 6.7 = 143.4 ms |
| Wrap | TIME_US `0xFFFFFFF0` is 16 µs before 0, and `0x10` is 16 µs after it: 32 µs |

## Clear start

Every run on the machine begins with it, and all checks judge it. EV_PENDING is
the value that selects.

| Part | Expected |
| --- | --- |
| Start sequence | HW_ID and HW_CAPS are read before the first write. Random retained RAM: count := 0, then magic. Record 0 := `S`, start. FEAT_OFFER := both words. TIMER_CMP := `S` + 10,000, then TIMER_ON := 1. FW_STATE := 1, at most 10 ms after the CPU start |
| Runs 1 to 8 | Serve events 0, 1, 2, 3, 4, 5, 6, 7. Runs 4 and 8 rotate. Behind LINK the first pending event is CTRL in run 4, and behind CTRL it is LINK in run 8 |
| EV_PENDING in runs 1 to 8 | `0xDF`, `0xDE`, `0xDC`, `0xD8`, `0xD0`, `0xC0`, `0xC0`, `0x80`. TIMER is software-pending only, and its bit is cleared all the same |
| Run 3 | QUEUE_PENDING = `0x1FF`, QUEUE_PENDING := `0x1FF`, then Q_STATE and Q_HOST of 9 queues |
| Run 6 | No sweep, because nothing is due. TIMER_CMP := `S` + 10,000, TIMER_ON := 1 |
| Run 8 | LINK_STATE = 1, LINK_RATE = 10,000,000, HOST_STATUS := 1 |
| Trace | Records 0 to 3: start, FATAL at `P1`, HOST at `P2`, LINK at `P8`. Count 4 |
| Next pass | EV_PENDING = 0, feed, wait |

Each pass ends with WDOG_FEED. After a start that follows another one the magic is
valid, so the count goes on, and HOST_STATUS already has its value.

## Witnesses

*Raise* is an injected bit without a change of level. The changes of level are:

| Event | Change | Value that the handler reads |
| --- | --- | --- |
| FATAL | `set_misuse(1)` | ERR_STICKY = 1. Then ERR_STICKY := 1 and an early sweep |
| HOST | `set_driver_ok` with all offered features and no queue enabled | HOST_STATE = 2 |
| QUEUE | `set_host_enable(q, true)`, DRIVER_OK clear | Q_HOST = 1 |
| CTRL | `post_command` with `ff ff`, an unknown command | CC_STATE = `0x00020001`, CC_SEQ = 1 |
| TABLE | `hold_old_generation(true)` | TBL_OLDEST = `0xFFFFFFFF`, TBL_GEN = 0 |
| MBOX | `post_request` with 20 bytes `00`, a header with a wrong `crc` | MB_STATE = `0x00140001` |
| LINK | `set_link(false, 0)` | LINK_STATE = 0, LINK_RATE = 10,000,000. HOST_STATUS := 0 |

Later stages answer the two bad requests with an error in the same pass: CC_DONE
with ERR, and E_CRC with MB_DONE. The rows accept this answer, and that the slot
is empty behind it. The emptied slot is one more change of level, so one more run
may find it empty (DEV-04). Later stages do nothing for the other changes.

The request passes check 1 of the [mailbox](../spec/management.md#mailbox), because
its 20 bytes are 20 + `length` 0. Check 2 rejects it: the CRC-32 of 20 bytes `00` is
`0x0FD59B8D`, and `crc` is 0. So it uses no `seq` and changes no record (MBX-02).
MB_STATE is 20 · 2^16 + 1.

### Limits of the stimuli

A stimulus outside these limits is a mistake of the test, and no firmware can be
judged by it. Self-tests hold the changes above against them, and CHK-REG rejects a
level that cannot exist.

| Stimulus | Limit | From | Used here |
| --- | --- | --- | --- |
| `post_request` | 20 to 256 bytes, slot empty | [Mailbox](../spec/management.md#mailbox) | 20 bytes, once after power-on |
| `post_command` | 2 to 4,096 bytes in the window, slot empty | RNG-16, [parameters](../spec/behavior.md#parameters) | 2 bytes, once after power-on |
| `set_driver_ok` | Offered features, with VERSION_1, CTRL_VQ and MQ. No reset requested | HIF-01, HIF-03, DEV-02 | All offered, no reset |
| `request_reset` | At any time. It clears DRIVER_OK | DEV-02 | Once, DRIVER_OK clear |
| `set_host_enable`, `raise_queue` | Queue 0 to 8, small profile 0 to 4 | [Parameters](../spec/behavior.md#parameters) | 0 to 8. Small: none |
| `set_link` | 1,000,000 kbit/s or more. Ignored while down | [Parameters](../spec/behavior.md#parameters) | Down, up at 10,000,000, and 1,000,000 |
| `set_misuse` | Bits 0 to 4 of ERR_STICKY | [Queue states](../spec/device-interface.md#queue-states) | Bit 0 |
| `raise_event`, `lose_next` | Events 0 to 7. QUEUE is raised through a queue | [Events](../spec/device-interface.md#events) | All |
| `restart_cpu` | Cause 1 to 3 | START_CAUSE | 2 |
| `hold_old_generation` | TBL_OLDEST is TBL_GEN − 1, modulo 2^32 | `interface/testbench.hpp` | TBL_GEN 0 |
| Power-on | Any time, fill, identity and version | `interface/testbench.hpp` | As in the rows |

### Rows

| Row | Stimulus | Expected | Neighbor |
| --- | --- | --- | --- |
| W-LOP-01 | Clear start, idle. At one time raise 0, 1, queue 0, 3, 4, 6, 7 | Runs 9 to 15 serve 0, 1, 2, 3, 4, 6, 7. EV_PENDING = `0xDF`, `0xDE`, `0xDC`, `0xD8`, `0xD0`, `0xC0`, `0x80`. QUEUE_PENDING := `0x001`. Then idle. Run 12 rotates, and behind LINK the first pending event is CTRL | HOST raised again after the last access of run 10: runs 9 to 16 serve 0, 1, 1, 2, 3, 4, 6, 7. Run 12 rotates to QUEUE, and in run 16 only LINK is left |
| W-LOP-02 L1 | `pending_select`, every pending value 1 to 255, runs 1 to 256, every last rotating event | Runs 4, 8, … give the first pending event behind the last rotating one, all others the lowest bit. All eight pending, runs 1 to 32: run 4 · `k` gives `k` − 1, the others 0 | One event left out, eight cases: each other event within 28 runs |
| W-LOP-02 L3 | From power-on, raise each event again after its clear, queue 0 for QUEUE | Run 4 · `k` serves `k` − 1 for `k` = 1 to 8. The other 24 runs serve FATAL. Run 12 writes QUEUE_PENDING := `0x1FF` | After run 8 only QUEUE and LINK are kept pending: run 12 QUEUE, 16 LINK, 20 QUEUE, 24 LINK, all others QUEUE |
| W-LOP-02 three | After run 8 keep QUEUE, TIMER and MBOX pending | Runs 12, 16, 20, 24 serve 2, 5, 6, 2, all others 2 | Only QUEUE is kept pending: every run serves 2. Only LINK: every run serves 7 |
| W-LOP-03 | After run 8 keep QUEUE and MBOX pending, for 1 s | One CPU start. 99 or 100 sweeps. TIMER is served within 12 runs. Every pass feeds | Idle for 1 s: the same, with at most 1,200 passes |
| W-LOP-07 | Idle at `S` + 10,100 µs: `lose_next(TIMER)`, then change the enable of queue 0 after each clear of QUEUE | Loss at `S` + 20,000 µs. No feed from age 50,000 µs on. CPU start with cause 1 at 140,000 ± 51.2 µs after the loss, which is within 155 ms. Then a normal start and a sweep 10 ms later | Nothing lost: no CPU start for 200 ms |
| W-LOP-08 L2 | TIME_US starts at `0xFFFFFFF0`. TIMER_CMP := `0x10` at 0, TIMER_ON := 1 at 100 ns | EV_PENDING = `0xDF` at 31,900 ns and `0xFF` at 32,000 ns, TIMER_ON = 0. Cleared, it stays `0xDF` for 1 ms | TIMER_CMP := `0xFFFFFFEF`: fires at 100 ns |
| W-LOP-09 L1, L2 | TIME_US 1,000. TIMER_CMP `0x800003E7`, `0x800003E8` | `0x3E8` − TIMER_CMP = `0x80000001`, `0x80000000`: negative. Not reached, and not fired after 10 µs | `0x800003E9`: `0x7FFFFFFF`, reached and fired at once |
| W-LOP-11 | Clear start, then one change of the table above, each after a power-on of its own. Queue 3 is enabled right before the first sweep reads its Q_HOST | In each of the 8 kinds of pass the clear precedes the first read of the level, and every level of the event is read. The sweep sees Q_HOST = 1 with bit 3 of QUEUE_PENDING set, so the next pass writes `0x008` | A lost LINK change: the sweep reads LINK_STATE = 0, then EV_PENDING with bit 7 clear |
| W-LOP-14 | At `S` + 10,100 µs: `lose_next(e)`, then the change of `e`. QUEUE with queues 0 and 8. Second case: the change comes in the first sweep, as soon as that has read every level register of `e` | The sweep due at `S` + 20,000 µs finds it, and the next pass serves `e` while its bit reads 0. In both cases at most 15 ms after the loss. QUEUE writes `0x1FF`. LINK writes HOST_STATUS := 0 | Without `lose_next`: the next pass serves it, long before the sweep |
| W-LOP-14 hidden queue | As above with queue 1, and queue 0 raised right after the sweep pass cleared TIMER | The next pass serves QUEUE with `0x1FF`, not `0x001` | Queue 1 not lost: `0x002` before the sweep and `0x001` after it |
| W-LOP-16 | Idle, then one at a time raise HOST, LINK, TIMER, TABLE | Records 4 and 5: `P9`, HOST and `P10`, LINK. Count 6 | Nothing raised until `S` + 9 ms: count 4 |
| W-LOP-17 | At `S` + 10,100 µs: `lose_next(e)`, then one change. LINK_RATE = 1,000,000 with the link up. HOST_STATE = 1 by `request_reset`. Q_HOST = 1 of one of the queues 1 to 7. After a first change at `S` + 1 ms, which is served: link up at the old rate, Q_HOST = 0 of queue 0, TBL_OLDEST = 0 | The sweep due at `S` + 20,000 µs finds it, and the next pass serves `e` while its bit reads 0, and reads the new value. At most 15 ms after the loss. QUEUE writes `0x1FF` | Without `lose_next`: the next pass serves it |
| W-LOP-18 | TIMER raised 100 to 1,600 ns before the first sweep is due at `S` + 10,000 µs, in 16 steps of one access. In at least one of them the timer fires in run 9 before its clear | Run 9 serves TIMER. If its pass time is `S` + 9,999 µs it does not sweep, and it arms the timer, which fires at once. In all steps 1, 2 and 3 sweeps are over 100 µs after `S` + 10, 20 and 30 ms. One CPU start | TIMER raised at `S` + 5 ms: the timer stays armed, the same sweeps |
| W-RAC-12 | Idle. Raise `e` of 1, 3, 4, 6, 7. The change of `e` after the clear | Run 9 reads the new level. Run 10 has the bit of `e` again and writes only the clear, the trace, WDOG_FEED and HOST_STATUS with its present value. Then idle. After an answer in run 9 the level is that of the empty slot | (a) The change before the clear: run 9 only, with the new level. (b) The change one access later: run 10 reads the new level. After an answer in the last run one more is accepted |
| W-CPU-08 | State filled with `0x00`, `0xA5`, `0xFF`. LINK change at `S` + 1 ms, CPU restart with cause 2 at `S` + 5 ms, queue 0 enabled at 6 ms, until 25 ms | Three equal records, every entry | The same without a restart, until 5 ms |
| W-CPU-17 | Power-on, idle, CPU restart with cause 2 at `S` + 5 ms | Both starts as under *Clear start*, also in the small profile with `0x01F` queues. Before FW_STATE := 1 there is no write to a queue register, a setting or a rate. The second start: EV_PENDING = `0xDF`, record with cause 2, count goes on | HW_ID `0x4E494332`, and version 2: no write before FW_STATE := 2, then one access in each pass, WDOG_FEED |
| W-CPU-19 | CPU restart with cause 2 at `S` + 10,000 µs − 100 ns. A second case raises TIMER at `S` + 5 ms and restarts at the same time | Runs 1 to 8 of the second start read EV_PENDING as in *Clear start*, bit 5 is 0. With the new start time `S2`: no sweep up to `S2` + 9,900 µs, one up to `S2` + 10,100 µs | Restart at `S` + 5 ms: the start sequence sets the timer anew before the old time comes |

### Inputs of the sweep

Each register that the [sweep](../spec/firmware.md#sweep) reads, and the row that
changes it while all others stay.

| Input | Row |
| --- | --- |
| ERR_STICKY, HOST_STATE bit 1, TBL_OLDEST, MB_STATE, LINK_STATE | W-LOP-14 |
| CC_STATE with CC_SEQ | W-LOP-14. The hardware changes both at once |
| Q_HOST | W-LOP-14 for queues 0 and 8, W-LOP-17 for 1 to 7 |
| HOST_STATE bit 0, LINK_RATE | W-LOP-17 |
| Back to the power-on value | W-LOP-17 for Q_HOST, TBL_OLDEST and LINK_STATE. A slot becomes empty only by an answer or an abort, from stages 2, 3 and 6 on |
| Q_STATE, TBL_GEN, CC_SEQ alone | Impossible in stage 1. They need queue commands and commits, from stages 2 and 3 on |

### Gate

| Part | Stimulus | Expected |
| --- | --- | --- |
| Longest wait | From the end of the start sequence, for 100 ms, raise each event again right after its clear, queue 0 for QUEUE | HOST to LINK wait exactly 32 runs at the longest, FATAL 2. No wait is longer than 0.85 ms of virtual time. No CPU restart. Then the loop drains to idle |
| Lost event | The seven runs of W-LOP-14 | As there |

FATAL waits 2 runs when a rotating run between serves another event. A shorter
longest wait than 32 means that the load did not saturate, which is a failure of
the test.

### Structure

| Row | Expected | Neighbor |
| --- | --- | --- |
| W-FWK-01 | All objects of the firmware together have one object in writable sections. No initialized writable data | A constant table, also one of pointers |
| W-FWK-02 | No statement with two calls of `hal` functions that access the device. A condition is a statement of its own. No address of the [address map](../spec/device-interface.md#address-map) and no base of `interface/registers.h` outside `hal` | The same accesses in two statements |
| W-FWK-03 | No cycle in the call graph, no indirect call without a listed target set. Undefined symbols: `device_read32`, `device_write32`, `memcpy`, `memmove`, `memset`, `memcmp` | A bounded loop |
| W-FWK-04 | Every include and every call leads to the same module or to one above it in the [module table](../spec/firmware.md#structure) | `health` calls `trace` |

## What stays free

A check that rejects one of these is wrong:

- where a pass reads TIME_US for the first time, as long as this precedes its use
- extra reads. Only a read of the level of the served event before its clear is excluded, by DEV-05
- the order of the reads in a sweep, one pending read for all levels or one for each, and none for a level that is as expected
- HOST_STATUS written again with the value it has
- the magic of the trace written again when it is valid
- an extra sweep after a late one
- a TIMER_CMP before the next due sweep, which later stages use for other deadlines
- the order of `level` and `pending` entries of one change
- reserved bits in a write that clears pending bits

## Readings

Where the text leaves room, the checks accept both results. None of them changes
what a row expects.

| Rule | Question | Accepted |
| --- | --- | --- |
| Loop step 2 | Does a QUEUE pass also write bit 2 to EV_PENDING, which is read-only there? | With and without. The write to QUEUE_PENDING serves |
| Observation record | Does a run that ends while the CPU waits record a `wait_end`? | Both |
| Observation record | Does a wait that ends at once have marks? | Both, if EV_PENDING is not 0 |

## Defects

The *change* is what qualification builds. The *entry* is the first one at which
the check must fail. The rule before it is the one that the check reports. The
[table](detectors.md#firmware-defects) of all defects names the rules that the
change breaks.

| ID | Change | Test and trigger | Check, rule and entry | Neighbor |
| --- | --- | --- | --- | --- |
| F-11 | The LINK handler reads LINK_STATE and LINK_RATE, then clears the bit | W-RAC-12 LINK, change after the clear | CHK-LOOP, DEV-05: the clear of run 8 | W-RAC-12 MBOX, judged after the clear start |
| F-36 | The age of the sweep is not compared | W-LOP-07, loss | CHK-TIME, LOP-06: first feed at age 50,000 µs or more | W-LOP-07 without the loss |
| F-37 | A rotating run serves the pending event with the lowest number, as every other run does | W-LOP-02 three | CHK-LOOP, LOP-02: the clear of run 16, QUEUE for TIMER | W-LOP-02, only QUEUE |
| F-44 | The time of the last feed is a file-scope variable of `core` | W-FWK-01 | CHK-BUILD, FWK-01: a second writable object | A constant table |
| F-45 | The sweep reads QUEUE_PENDING before Q_STATE and Q_HOST | W-LOP-11, queue 3 enabled right before the sweep reads its Q_HOST | CHK-LOOP, LOP-05: the end of the sweep pass, or QUEUE_PENDING := `0x1FF` for `0x008` in the next one | A sweep without a change |
| F-73 | TIMER comes before TABLE in the priority | W-LOP-01, both pending after the start | CHK-LOOP, LOP-01: the clear of run 5, TIMER for TABLE | L1 only: one of the two pending |
| F-75 | A static function of `core` copies an array by calling itself | W-FWK-03 | CHK-BUILD, FWK-03: a cycle | The same function as a loop |
| F-98 | The first rotating run begins with LINK | W-LOP-02 L3 | CHK-LOOP, LOP-02: the clear of run 4, LINK for FATAL | W-RAC-12 MBOX, judged after the clear start |
| F-105 | The sweep reads LINK_STATE and LINK_RATE and ignores them | W-LOP-14 LINK, loss | CHK-TIME with CHK-LOOP [masked](detectors.md#qualification-rules), LOP-05: first entry more than 15 ms after the loss | W-LOP-14 MBOX |
| F-106 | FW_STATE := 1 comes before FEAT_OFFER | W-CPU-17, power-on | CHK-HOST, HIF-01: the write to FW_STATE | W-CPU-17, judged from the second start |
| F-109 | `trace` calls a function of `health` | W-FWK-04 | CHK-BUILD, FWK-04: the call or its include | `health` calls `trace` |
| F-110 | The sweep reads LINK_RATE and ignores it | W-LOP-17 LINK_RATE, loss | CHK-TIME with CHK-LOOP masked, LOP-05: first entry more than 15 ms after the loss | W-LOP-14 LINK |
| F-111 | A TIMER pass sets TIMER_CMP and TIMER_ON only if it swept | W-LOP-18, raised 100 ns before | CHK-TIME, LOP-05: the end of run 9 | W-LOP-18, raised at `S` + 5 ms |
| M-35 | A clear also removes a bit that was set after it at the same time | W-RAC-12 LINK, change after the clear | CHK-REG, register contents: the next read of EV_PENDING, `0x00` for `0x80` | W-RAC-12 (b), one access later |
| M-69 | A CPU start does not clear TIMER_ON | W-CPU-19, 100 ns before | CHK-REG, DEV-01: TIMER_ON falls to 0 at `S` + 10,000 µs, after the first access of the second start | W-CPU-19, restart at `S` + 5 ms |

*Judged after* a point means that the neighbor reports only what happens behind it.
The part before it contains the trigger of the defect itself, and the row next to
it judges that part.

F-37 does not show in run 12. Run 8 served LINK, and behind it the first of QUEUE, TIMER
and MBOX is QUEUE, which also has the lowest number. Run 16 goes on behind QUEUE and
serves TIMER. A run that serves the highest number would show in run 12, but that is
another defect: TIMER and MBOX would not both starve.

F-98 shows in every clear start, because run 4 rotates there. So the neighbor is judged
behind it.

F-105 and F-110 need the mask, because a level that differs already obliges the sweep
(LOP-05). CHK-LOOP knows it at the end of that pass, long before the 15 ms end.
