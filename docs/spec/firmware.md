# Firmware

## Structure

| Module | Owns |
| --- | --- |
| `hal` | Every device access |
| `pending` | Software-pending bits, request for an early sweep |
| `trace` | Trace, panic record |
| `store` | Retained record |
| `report` | Asynchronous events, fault counters |
| `settings` | Settings transactions |
| `qos` | Demand estimate, allocation, rate writes |
| `queue` | One reconciler per virtqueue |
| `ctrl` | Control command parsing, validation and completion |
| `dev` | Hardware check, feature offer, host reset, link |
| `mgmt` | Mailbox |
| `health` | Detectors, start of a recovery |
| `core` | Start sequence, loop, dispatch, software timers, watchdog |

The table is in dependency order.

- **FWK-01** All mutable firmware state is in one structure that the start function initializes completely.
- **FWK-02** Only `hal` accesses device addresses, with at most one access per C statement. Other modules name a register by its offset in `interface/registers.h`.
- **FWK-03** The firmware allocates no memory dynamically and uses no recursion.
- **FWK-04** A module includes and calls only modules above it in the table.

For FWK-04, `core` calls the reset step of `dev` after the reconcilers of `queue`,
and passes the result of the feature check of HIF-03 to them. The headers in
`interface/` are outside the module order.

FWK-01 lets the native build restart by overwriting that structure with a
pattern. "Completely" includes padding, because states are compared byte by byte.
FWK-02 keeps the access order equal in both builds.

## Loop

Each pass selects one event, clears it, runs its handler and returns to the
loop. An event is pending if its EV_PENDING bit or its *software-pending* bit is
set. Firmware sets software-pending bits itself. With nothing pending the CPU
waits for an event.

1. Read EV_PENDING once and select an event by LOP-01 or LOP-02. With nothing pending, go to step 4. This is an *idle pass*.
2. Clear the event: drop its software-pending bit and write its bit to EV_PENDING, even if only the software-pending bit was set. For QUEUE, read QUEUE_PENDING and write to it the queues to serve: those read as pending, or every queue if the software-pending bit was set. This write is the moment at which the event is *served*.
3. Run the handler. It reads the level and acts.
4. Feed the watchdog by LOP-06. This is the last access of every pass, idle passes included.

After an idle pass the CPU waits until EV_PENDING is not 0. A bit that is already
set ends the wait at once. *Pass time* is the value of the first TIME_US read in a
pass. Trace, software timers and the age of the sweep use it. The start sequence
is not a pass. Its first TIME_US read is the *start time*.

Priority: FATAL, HOST, QUEUE, CTRL, TABLE, TIMER, MBOX, LINK.

- **LOP-01** Except on a rotating pass, the highest-priority pending event is served.
- **LOP-02** Every 4th pass that runs a handler is a *rotating pass*. It serves the first pending event after the one that the previous rotating pass served, in cyclic priority order. The first one after a start begins with FATAL. The count starts at 0 with each CPU start and leaves out idle passes.
- **LOP-03** A handler never waits for hardware. It issues a command, sets a deadline and returns.
- **LOP-04** A pass makes at most 256 device accesses, and its [cost](#computing-time) is at most 100 µs. This holds for every pass, idle passes included.
- **LOP-05** A sweep runs every 10 ms. It compares each level with what the firmware expects, reads the level before the pending bit, and sets the software-pending bit where they differ. The [table](#sweep) gives the details.
- **LOP-06** The watchdog is fed at the end of a pass, only if the last sweep is less than 50 ms old. The CPU start counts as a sweep. The age is the difference of the two pass times.

LOP-02 guarantees that each pending event is served within 8 × 4 = 32 passes
that run a handler, counted after the pass in which it became pending. With the
rest of that pass, a wait lasts less than 33 passes. At 100 µs each, the *LOP-02
bound* is 3.3 ms, computing time included. In virtual time alone a pass takes at
most 25.6 µs, and the wait stays below 0.85 ms.

| Constant | Value | Reason |
| --- | ---: | --- |
| Accesses per pass | 256 | Largest settings commit plus margin |
| Cost of a pass | 100 µs | 33 passes give the LOP-02 bound |
| Sweep period | 10 ms | Three times the LOP-02 bound |
| Watchdog | 100 ms | Ten sweeps |
| DMA deadline | 20 ms | 100 times the largest normal DMA latency |
| Abnormal starts | 3 in 10 s | Initial choice |

The [table of the deadlines](#deadlines-in-numbers) derives every longer bound from these.

### Computing time

Virtual time counts device accesses only, so that both builds see the same time. A
real CPU also needs time to compute. The *reference CPU* executes 100 million
instructions per second. This is an assumption about a small controller.

The *cost* of a pass is its time on the reference CPU: 0.1 µs for each device
access and 0.01 µs for each instruction. In units of 10 ns the limit of LOP-04 is
10 × accesses + instructions ≤ 10,000. A pass with 256 accesses has 7,440
instructions left.

| Term | What counts |
| --- | --- |
| Instruction | Each one that the RV32 build executes, built with its normal options. A compressed one counts as one. The load or store of a device access counts as an instruction and as an access |
| Pass | From the first instruction of `firmware_pass` to the last one before `firmware_pass` begins again. The loop around it and the wait instruction belong to the pass before them. Waiting costs nothing |
| Start sequence | From the first instruction of the image to the last one before the first pass |

No instruction is left out, so the costs add up to the whole time of the CPU. A
pass that a CPU restart cuts off is no complete pass, and LOP-04 does not judge it.
Bounds hold in virtual time, and also on the reference CPU with this time added.

A sweep is never split over passes, and an execution of a control command ends its
pass early only in step 4 or 5. One more wait of 3.3 ms would break the 15 ms for a
lost event, CCX-04 and CCX-05. Other work that does not fit LOP-04 is split, and
each further pass adds one LOP-02 bound to its deadline.

### Sweep

Only a TIMER pass sweeps, so a lost TIMER event ends with the watchdog. The first
sweep is due 10 ms after the start time, and each later one 10 ms after the
previous one was due. A TIMER pass sweeps if a sweep is due or requested. An
*early sweep* is such a request together with the software-pending bit of TIMER.
It does not move the schedule.

Every TIMER pass then sets TIMER_CMP to the earliest due time and arms the timer,
even if nothing was due. The clear can erase a timer that fired just before it.
Arming fires that timer again by DEV-01.

| Event | Levels read | Expected |
| --- | --- | --- |
| FATAL | ERR_STICKY | 0 |
| HOST | HOST_STATE | Last service |
| QUEUE | Q_STATE and Q_HOST of every queue | Last service of this queue |
| CTRL | CC_STATE, CC_SEQ | Last service. Empty after CC_DONE |
| TABLE | Whether TBL_OLDEST equals TBL_GEN | Last service. Not equal while a command or a host reset waits for it |
| MBOX | MB_STATE | Last service. 0 after MB_DONE |
| LINK | LINK_STATE, LINK_RATE | Last service |

*Last service* is the value that the handler of this event read last. Reads by
other handlers do not count, because they do not do the work of this event. The
event is lost if a level differs and its pending bit is clear. Only then is the
software-pending bit set. For QUEUE this is the bit of the queue whose level
differs, so another pending queue does not hide the loss. Within these rules the
order of the reads is free.

## Start

| Step | Action |
| ---: | --- |
| 1 | Check HW_ID, interface version and sizes in HW_CAPS before any write. `P` must be 1 to 4, with at most 16 unicast and 32 multicast entries. On mismatch write FW_STATE 2. From then on the firmware only feeds the watchdog, once per pass, and LOP-06 does not apply |
| 2 | Repair the trace header and write trace record 1. Load the newest valid retained record, or defaults. After a watchdog or panic start, add the start time, apply HLT-04 and commit |
| 3 | Write FEAT_OFFER. The value is the same on every start |
| 4 | Arm the sweep timer and set every software-pending bit, TIMER included |
| 5 | Report the START event, then CONFIG_LOST, ABNORMAL_START and FAILED as they apply |
| 6 | Write FW_STATE 1, or 2 under HLT-04 |

- **STA-01** The start sequence itself writes no queue command, no rate and no setting.
- **STA-02** FW_STATE becomes 1 or 2 within 10 ms of the CPU start. The cost of the whole start sequence is at most 10 ms.
- **STA-03** Without a valid retained record, policy returns to defaults and host settings stay.

## Queue reconciler

A reconciler compares the wanted state with the actual state and issues at most
one command per call. A QUEUE pass calls it for each served queue, a HOST pass for every
queue, and a TIMER pass for each queue whose deadline is over. All calls of a pass share
one read of HOST_STATE, which comes before the first read of Q_STATE. A pass reads
FEAT_DRIVER and LINK_RATE at most once.

*Wanted* is RUN if the queue is host-enabled, DRIVER_OK is set, the features
pass HIF-03 and the queue is not under recovery. Otherwise it is stopped.

| Actual | Wanted RUN | Wanted stopped | RESET_REQ set |
| --- | --- | --- | --- |
| DISABLED | START | None | None |
| RUN | None | STOP | ABORT |
| STOPPING | ABORT after 20 ms | ABORT after 20 ms | ABORT |
| ABORTING | FORCE after 20 ms | FORCE after 20 ms | FORCE after 20 ms |
| HALTED | RESUME | None | RELEASE |
| ERROR | None | STOP | ABORT |

The hardware state is read once per call. A command that has become illegal in between is
race R13.

A deadline belongs to one visit of STOPPING or ABORTING. It starts at the pass time of the
first call that reads this state, and no later read, event or reset moves it. It is over
when the pass time has reached its start + 20,000 µs, by the comparison of DEV-01. A CPU
start forgets it. A TIMER pass arms the timer for the earliest of all deadlines and the
next sweep. No other pass has to arm it: a deadline is 20 ms away, and the next sweep
comes earlier. Checks of a deadline allow 100 µs, because the firmware reads the time
before it acts.

A sweep reads Q_AGE_US of each queue that it finds in RUN or ERROR while no reset is
requested. More than 20,000 puts the queue *under recovery*, and the same pass calls its
reconciler.

- **QRC-01** The reconciler issues exactly the command in the table.
- **QRC-02** A queue in ERROR is reported once per CPU start and visit. It stays there until the host stops or resets it, or until recovery. After RESUME it meets the bad chain again.
- **QRC-03** A ring stop reaches HALTED within 60 ms, even if DMA never finishes.
- **QRC-04** Before START or RESUME of a TX queue, firmware writes Q_RATE = min(f, x) of the [allocator](qos.md) and Q_BURST = 3,036.
- **QRC-05** A queue *under recovery* counts as wanted stopped until a call reads HALTED. Then recovery ends, and this call already uses the new wanted state. Recovery may start again at once if DMA sticks again.
- **QRC-06** After a write of FORCE, also a refused one, the same pass calls the reconciler of this queue once more. It reads HALTED in both cases, so the queue is released or resumed without another wait.

### Deadlines in numbers

One *wait* is 3.4 ms: the LOP-02 bound, and the pass that ends it. A frame holds its
generation for at most 0.6 ms: classification, data, and the return behind the chain
before it, each at most 0.2 ms.

| Bound | Steps | Sum |
| --- | --- | ---: |
| QRC-03, 60 ms | STOP, STOPPING is read, 20 ms, ABORT, ABORTING is read, 20 ms, FORCE | 40 + 5 · 3.4 = 57.0 |
| RST-05, 40 ms | ABORT, ABORTING is read, 20 ms, FORCE with RELEASE and the defaults, frames in classification 0.2 ms, RESET_DONE | 20 + 4 · 3.4 + 0.2 = 33.8 |
| CCX-04, 10 ms | COMMIT, frames 0.6 ms, CC_DONE | 2 · 3.4 + 0.6 = 7.4 |
| CCX-05, 95 ms for each further operation | Age 20 ms, next sweep 10 ms, STOP in the sweep, STOPPING is read, 20 ms, ABORT, ABORTING is read, 20 ms, FORCE with RESUME, command read 0.2 ms, COMMIT, frames 0.6 ms, CC_DONE, status byte 0.2 ms | 70 + 7 · 3.4 + 1.0 = 94.8 |
| CCX-05, 120 ms | The first execution up to a status byte that sticks, 7.4 ms, and the line above | 102.2 |
| Report of stuck DMA, 35 ms | Age 20 ms, next sweep 10 ms, the sweep | 30 + 3.4 = 33.4 |

A pass that calls several reconcilers is never split. A split would add a wait to each
step, and a ring stop would need 74 ms.

| Pass with nine queues | Accesses at most |
| --- | ---: |
| QUEUE: nine START, with the rates of four TX queues | 71 |
| QUEUE: nine RELEASE and the whole reset step | 80 |
| HOST: nine RELEASE and the whole reset step | 82 |
| QUEUE: nine FORCE, nine RELEASE and the whole reset step | 134 |
| HOST: nine FORCE, nine RELEASE and the whole reset step | 136 |
| TIMER: sweep, nine FORCE, nine RELEASE and the whole reset step | 164 |

A QUEUE or HOST pass writes FORCE too, if it runs when the deadline is over and the TIMER
pass has not come yet. The sums use these parts:

| Part | Accesses |
| --- | ---: |
| QUEUE, without calls: EV_PENDING, QUEUE_PENDING read and written, TIME_US, HOST_STATE, WDOG_FEED | 6 |
| HOST, without calls: EV_PENDING read and written, TIME_US, trace record 2, HOST_STATE, WDOG_FEED | 8 |
| TIMER, without calls: EV_PENDING read and written, TIME_US, sweep with 27 levels and the two pending registers, HOST_STATE, TIMER_CMP, TIMER_ON, WDOG_FEED | 36 |
| A call with a command: Q_STATE, Q_HOST, Q_CMD, trace record 3 | 6 |
| START or RESUME as well: both words of FEAT_DRIVER and LINK_RATE once in a pass, and Q_RATE and Q_BURST for each TX queue | 3, and 2 each |
| Reset step: 9 Q_STATE, TBL_OLDEST and TBL_GEN, three writes of TBL_CTL, TBL_OLDEST and TBL_GEN again, RESET_DONE, trace record 6 | 20 |

A trace record takes 3. No sweep reads Q_AGE_US while a reset is requested. The TIMER pass
leaves 10,000 − 1,640 = 8,360 instructions for a sweep, 18 calls and 19 trace records.

## Host reset

While RESET_REQ is set:

1. Reconcile every queue to DISABLED.
2. When every queue is DISABLED and TBL_OLDEST equals TBL_GEN: BEGIN, DEFAULTS, COMMIT, once per request and CPU start.
3. When TBL_OLDEST equals TBL_GEN again, write RESET_DONE.

Steps 2 and 3 are the *reset step*. It follows the calls of the reconciler in every pass
that calls it and finds RESET_REQ set. If it waits for old generations, it also runs in a
TABLE pass, after a waiting command. It reads Q_STATE of every queue itself, so a queue
that this pass has released counts already. Both of its steps belong to one pass if
nothing holds an old generation. Otherwise the TABLE event or the sweep continues it.
*Once per request* ends with RESET_DONE, which is followed by trace record 6.

- **HRS-01** RESET_DONE is written only after steps 1 to 3 in this order. A pending command can therefore not commit after the defaults: a command is in the slot only while the control queue is in RUN, STOPPING or ERROR, and step 1 empties the slot.
- **HRS-02** The result is the same when the procedure restarts from any intermediate point.

## Control command execution

1. Read CC_STATE and CC_SEQ. If the slot is not FULL, or holds the number of a command that waits in step 4 or 5, return. If another command waits, drop it.
2. Record CC_SEQ and write trace record 4. Copy up to 312 bytes of the command into firmware memory. For a longer MAC_TABLE_SET copy the counts and only the entries that will be stored.
3. Validate. On failure go to step 6 with ERR.
4. If TBL_OLDEST differs from TBL_GEN, return. The TABLE event or the sweep continues here. Otherwise BEGIN, edit, COMMIT.
5. Read TBL_OLDEST at once. If it differs from TBL_GEN, return and continue here on the TABLE event or the sweep.
6. Write CC_DONE with the status, then trace record 5.

- **CCX-01** Each word of the window is read at most once per execution. Validation and edit use the copy.
- **CCX-02** While a command waits in step 4 or 5, other events are served.
- **CCX-03** If the slot is empty or holds another number before BEGIN or before CC_DONE, the command is dropped.
- **CCX-04** Without fault injection, a command completes within 10 ms after it enters the command slot.
- **CCX-06** Steps 4 and 5 apply to every command that returns OK.
- **CCX-05** If one DMA operation never finishes, a command completes within 120 ms, through recovery of the stuck queue. Each further stuck operation of the control queue adds at most 95 ms.

A command *completes* when its status byte is visible to the host. The [table of the
deadlines](#deadlines-in-numbers) shows the sums. The times of CCX-04 and CCX-05 hold
while the control queue may run: it is host-enabled, no reset is requested and its ring
is good. They start again when the host enables the queue, and when a test stops holding
an old generation without a frame. After a bad ring a command waits until the host has
stopped and enabled the queue again (QRC-02).

One *execution* is one run from step 1 to step 6, over several passes if it waits.
An execution that waits continues in a TABLE pass. This pass reads TBL_OLDEST and
TBL_GEN, and waits on if they differ. Otherwise it reads CC_STATE and CC_SEQ for
CCX-03, and then goes on. The pass that starts an execution has read them already:
the slot changes within a pass only by commands of the firmware itself. In the same
way TBL_OLDEST can move only towards TBL_GEN before BEGIN, so nothing can come
between the comparison and BEGIN. A command that returns ERR writes nothing to
TBL_CTL and waits for nothing.

A command *waits* from the pass that returns in step 4 or 5 until a pass completes or
drops it. An emptied slot does not end this: a CTRL pass that finds the slot empty only
returns, and the next TABLE pass drops the command. Until then the [sweep](#sweep) still
expects TBL_OLDEST not equal to TBL_GEN. A CTRL pass that finds another number in a full
slot drops the command at once. The sweep then compares with the last service again,
unless the new command waits.

After step 6 the slot is empty, and the next command sets CTRL again. The emptied
slot is a change of the level too, so one more CTRL pass may find it empty.

A removed RX queue can receive no later frame: old generations are gone after
step 5, and the new generation does not select it. This gives CTL-17.

## Link

- **LNK-01** On a LINK event the firmware copies the link state to HOST_STATUS.
- **LNK-02** On a rate change the allocator uses the new rate in its next period.

## Health

| Fault | Detector | Reported within | Action |
| --- | --- | ---: | --- |
| Loop stuck | Watchdog | 100 ms, plus the start | CPU restart |
| Failed internal check, CPU exception | Firmware | The next start | Panic record, CPU restart |
| Lost event, except TIMER | Sweep | 15 ms | Software-pending bit, count |
| Lost TIMER event, if no other pass arms the timer | Watchdog | 155 ms, plus the start | CPU restart |
| DMA stuck in RUN or ERROR | Sweep: Q_AGE_US above 20 ms | 35 ms | Queue recovery |
| Interface misuse | ERR_STICKY bit 1 to 4 | The next FATAL pass | Count, sweep |
| No valid retained record | Start | Start | Defaults, CONFIG_LOST |

- **HLT-01** Each fault in the table is reported within its bound. A lost event whose bit is set again before the next sweep is served and not reported.
- **HLT-02** A handler reports at most 4 new faults per pass. Others follow in later passes.
- **HLT-03** A fault caused by host input is reported and never causes a CPU restart.
- **HLT-04** If the newest and the third newest watchdog or panic start are less than 10 s apart in TIME_S, the firmware enters the *failed state*: it saves a failed flag in the retained record, writes FW_STATE 2, shows the link down in HOST_STATUS and reports at most one FAILED event. Its fault counter is exact.
- **HLT-05** The failed state lasts across CPU restarts until a RESTART command. That command clears the flag, the start times and their number in the same commit as its reply.
- **HLT-06** In the failed state everything except LNK-01 and the allocator keeps working. The first pass, each LINK event, each accepted QOS_SET and QRC-04 then write Q_RATE = min(x, floor(C / `P`)) and Q_BURST by QOS-05, decreases first.

## Trace and panic record

The last 256 trace records of 8 bytes stay in retained RAM: u32 time, u8 code,
u8 queue, u16 argument. A header word holds the count of records written.

| Code | Record | Code | Record |
| ---: | --- | ---: | --- |
| 1 | Start: cause | 6 | Reset done |
| 2 | FATAL, HOST or LINK event served: event | 7 | Record commit: low 16 bits of the generation |
| 3 | Queue command: command | 8 | [Rate changed](#rate-record): rate in Mbit/s |
| 4 | Control command: class·256 + command | 9 | Fault: event type |
| 5 | Command completed: status | 10 | Mailbox request except LOG_READ: opcode·256 + status |

The time is the pass time, or the start time in record 1. Records 3 and 8 name a
queue, and record 9 if the fault has one. Otherwise the byte is `0xFF`. An
argument that the table does not give is 0. Record 2 is written at every service
of these events. A record is complete before the count includes it.

A full trace writes a new record over the oldest one. If the CPU stops in between, the
oldest place holds a mixture of both, and the other 255 records are whole. The next
start writes its record 1 to the same place, because the count did not include the
unfinished one. So the firmware never hands out a mixture. Only an image of the
retained RAM from the moment of the stop can show one, and a reader treats the oldest
record of such an image as in doubt.

A START command on queue 1 at 25,000 µs gives `a8 61 00 00 03 01 01 00`.

The panic record holds the magic `0x50414E43`, cause (1 failed check, 2 CPU
exception), program counter (0 in the native build), TIME_US, event being served
and trace count, one word each.

- **TRC-01** Trace and panic records are readable after a CPU restart. Of a full trace these are at least the newest 255.

### Rate record

Record 8 follows a write of Q_RATE if the new rate is not the last recorded one of this
queue, and 8 times their difference is at least the last recorded one. Both are in
kbit/s, without rounding and without a 32-bit wrap. After a CPU start the last recorded
rate is 0. The argument is floor(rate / 1,000), or 65,535 if that is less.

| Last recorded | New rate | Record |
| ---: | ---: | --- |
| 0 | 9,765 | Yes, argument 9 |
| 9,765 | 10,985 | No: 8 × 1,220 = 9,760 |
| 9,765 | 10,986 | Yes, argument 10: 8 × 1,221 = 9,768 |
| 9,765 | 976 | Yes, argument 0 |
| 9,765 | 100,000,000 | Yes, argument 65,535 |
