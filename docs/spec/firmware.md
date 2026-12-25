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
- **FWK-02** Only `hal` accesses device addresses, with at most one access per C statement.
- **FWK-03** The firmware allocates no memory dynamically and uses no recursion.
- **FWK-04** A module includes and calls only modules above it in the table.

For FWK-04, `core` calls the reset step of `dev` after the reconcilers of `queue`,
and passes the result of the feature check of HIF-03 to them.

FWK-01 lets the native build restart by overwriting that structure with a
pattern. FWK-02 keeps the access order equal in both builds.

## Loop

Each pass selects one event, clears it, runs its handler and returns to the
loop. An event is pending if its EV_PENDING bit or its *software-pending* bit is
set. Firmware sets software-pending bits itself. With nothing pending the CPU
waits for an event.

Priority: FATAL, HOST, QUEUE, CTRL, TABLE, TIMER, MBOX, LINK.

- **LOP-01** Except on a rotating pass, the highest-priority pending event is served.
- **LOP-02** Every 16th pass that runs a handler is a *rotating pass*. It serves the first pending event after the one that the previous rotating pass served, in cyclic priority order. The first one after a start begins with FATAL.
- **LOP-03** A handler never waits for hardware. It issues a command, sets a deadline and returns.
- **LOP-04** A handler makes at most 256 device accesses and executes at most 20,000 RV32 instructions, in the RV32 build with its normal options.
- **LOP-05** A sweep runs every 10 ms. It compares each level with what the firmware expects, reads the level before the pending bit, and sets the software-pending bit where they differ.
- **LOP-06** The watchdog is fed at the end of a pass, only if the last sweep is less than 50 ms old. The CPU start counts as a sweep.

LOP-02 guarantees that each pending event is served within 8 × 16 = 128 passes.
A work item that does not fit LOP-04 is split over passes. One pass at the limit
takes 25.6 µs of virtual time, so the LOP-02 bound is 3.3 ms.

| Constant | Value | Reason |
| --- | ---: | --- |
| Accesses per handler | 256 | Largest settings commit plus margin |
| Sweep period | 10 ms | Three times the LOP-02 bound |
| Watchdog | 100 ms | Ten sweeps |
| DMA deadline | 20 ms | 100 times the largest normal DMA latency |
| Abnormal starts | 3 in 10 s | Initial choice |

Two DMA deadlines and up to five waits of 3.3 ms give the 60 ms bound of QRC-03.
One deadline and the same waits give the 40 ms bound of RST-05.

## Start

| Step | Action |
| ---: | --- |
| 1 | Check HW_ID and interface version. On mismatch write FW_STATE 2. From then on the firmware only feeds the watchdog, once per pass, and LOP-06 does not apply |
| 2 | Load the newest valid retained record, or defaults. After a watchdog or panic start, add the start time, apply HLT-04 and commit |
| 3 | Write FEAT_OFFER. The value is the same on every start |
| 4 | Arm the sweep timer and set every software-pending bit |
| 5 | Report the START event, then CONFIG_LOST, ABNORMAL_START and FAILED as they apply |
| 6 | Write FW_STATE 1, or 2 under HLT-04 |

- **STA-01** The start sequence itself writes no queue command, no rate and no setting.
- **STA-02** FW_STATE becomes 1 or 2 within 10 ms of the CPU start.
- **STA-03** Without a valid retained record, policy returns to defaults and host settings stay.

## Queue reconciler

A reconciler compares the wanted state with the actual state and issues at most
one command per call. It runs for QUEUE and HOST events and for deadlines.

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

Deadlines start when the firmware first sees the state. The hardware state is
read once per call. A command that has become illegal in between is race R13.
Checks of a deadline allow 100 µs, because the firmware reads the time before it
acts.

- **QRC-01** The reconciler issues exactly the command in the table.
- **QRC-02** A queue in ERROR is reported once per CPU start and visit. It stays there until the host stops or resets it, or until recovery. After RESUME it meets the bad chain again.
- **QRC-03** A ring stop reaches HALTED within 60 ms, even if DMA never finishes.
- **QRC-04** Before START or RESUME of a TX queue, firmware writes Q_RATE = min(f, x) of the [allocator](qos.md) and Q_BURST = 3,036.
- **QRC-05** A queue *under recovery* counts as wanted stopped until it has been HALTED once. Then recovery ends. It may start again at once if DMA sticks again.

## Host reset

While RESET_REQ is set:

1. Reconcile every queue to DISABLED.
2. When every queue is DISABLED and TBL_OLDEST equals TBL_GEN: BEGIN, DEFAULTS, COMMIT, once per request and CPU start.
3. When TBL_OLDEST equals TBL_GEN again, write RESET_DONE.

- **HRS-01** RESET_DONE is written only after steps 1 to 3 in this order. A pending command can therefore not commit after the defaults.
- **HRS-02** The result is the same when the procedure restarts from any intermediate point.

## Control command execution

1. If CC_STATE is not FULL, return.
2. Record CC_SEQ. Copy up to 312 bytes of the command into firmware memory. For a longer MAC_TABLE_SET copy the counts and only the entries that will be stored.
3. Validate. On failure write CC_DONE with ERR and return.
4. If TBL_OLDEST differs from TBL_GEN, return. The TABLE event or the sweep continues here. Otherwise BEGIN, edit, COMMIT.
5. Read TBL_OLDEST at once. If it differs from TBL_GEN, return and continue here on the TABLE event or the sweep.
6. Write CC_DONE with OK.

- **CCX-01** Each word of the window is read at most once per execution. Validation and edit use the copy.
- **CCX-02** While a command waits in step 4 or 5, other events are served.
- **CCX-03** If the slot is empty or holds another number before BEGIN or before CC_DONE, the command is dropped.
- **CCX-04** Without fault injection, a command completes within 10 ms after it enters the command slot.
- **CCX-06** Steps 4 and 5 apply to every command that returns OK.
- **CCX-05** If one DMA operation never finishes, a command completes within 120 ms, through recovery of the stuck queue. Each further stuck operation of the control queue adds at most 95 ms.

The 95 ms are 20 ms until the operation counts as stuck, 10 ms until the next
sweep, two DMA deadlines of 20 ms, and up to seven waits of 3.3 ms.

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
| 2 | FATAL, HOST or LINK event served: event | 7 | Record commit: generation |
| 3 | Queue command: command | 8 | Rate differs by at least 1/8 from the last recorded one: rate in Mbit/s |
| 4 | Control command: class·256 + command | 9 | Fault: event type |
| 5 | Command completed: status | 10 | Mailbox request except LOG_READ: opcode·256 + status |

A START command on queue 1 at 25,000 µs gives `a8 61 00 00 03 01 01 00`.

The panic record holds the magic `0x50414E43`, cause (1 failed check, 2 CPU
exception), program counter (0 in the native build), TIME_US, event being served
and trace count, one word each.

- **TRC-01** Trace and panic records are readable after a CPU restart.
