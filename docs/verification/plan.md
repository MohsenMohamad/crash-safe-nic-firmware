# Verification plan

The [specification](../spec/README.md) is the only source of expected behavior.
Exact scenarios are in [witnesses](witnesses.md), planted defects in
[detectors](detectors.md), and the rule map in [trace.csv](trace.csv). The
literal values of [stage 1](stage-1.md) and [stage 2](stage-2.md) are frozen.
[Automation](../automation.md) owns the test package, CI jobs, result states and
triage. Numbers here are limits, not results.

## Independence

| Rule | Enforcement |
| --- | --- |
| Expected values come from the specification or a public standard | Each witness cites rule IDs |
| Expectations are frozen before the implementation is read | A freeze commit per stage. A later change names its cause |
| The reference model shares no code with firmware or device model | Build check: no `firmware/` or `model/` include. Register offsets come from `interface/registers.h`, which holds no values |
| Protocol constants on the test side come from Linux UAPI headers | Firmware has its own constants |
| A missing result is not a pass | [Result states](../automation.md#results) are defined there only |

The work of a stage is split into five roles. Each role works in its own session,
from the specification and the public interfaces.

| Role | Writes | Does not read during the stage |
| --- | --- | --- |
| Contract | Specification changes and rulings, `interface/` | |
| Verification | Witnesses, reference model, continuous checks, coverage bins, bounded checks, rows of the planted defects, L0 checks | Firmware, device model, random host |
| Random host | Generator, schedule, replay, shrinking, fuzzing harness, and from stage 3 on the explorer of the small profile | Firmware, device model, defects |
| Implementation | Firmware. In a separate session, the device model and the adapter | Tests, reference model, defects, and the other half of the implementation |
| Qualification | Turns each frozen defect row into a patch of the merged source, runs the frozen checks, reports failures | |

The [handoffs](../handoff/README.md) name the files of each role. Implementation may
keep tests of its own in `firmware/tests` and `model/tests`. They give no credit
in `trace.csv`.

Nobody decides whether their own work is right:

- The random host only acts. The reference model and the checks of Verification judge each step, and count the bins and the minimum activity. The author of the random host may read them and changes none.
- The reference model is judged by hand-written cases that Verification takes from the witnesses, by published hash vectors and by planted defects of its own (R-01 to R-08).
- A bounded check needs a function of the firmware. `interface/firmware_units.h` declares these functions with their meaning. Verification writes harness, rule table and device stub from the declarations, and sees them fail on small faulty samples of its own. Qualification is the first to run them on the firmware.

A failure goes back to the implementation as a report without test code: rule
ID, stimulus, expected result and actual result.

The roles share one specification, so the same misreading can still enter all
parts. The Linux driver, published hash vectors, zlib and rational
arithmetic are outside partners. They miss illegal requests, races, deadlines
and the mailbox. A rule without an outside partner is reported as *single
interpretation*.

## Observation boundary

The observer sits in the device model.

| Recorded | Content |
| --- | --- |
| Firmware side | Every device access: order, time, address, value, build |
| Host side | Guest memory writes, used elements and indices, notifications, configuration space, vhost messages |
| Packets | Bytes, arrival, generation held, queue, outcome. The test that sends a frame keeps its bytes |
| Management side | Request and reply bytes, event ring writes |
| Control | Restarts, injected faults, clock steps, order of same-time events |

`interface/observation.hpp` defines the record and how a gap in it shows. An
incomplete record is ERROR. A request to inject a fault is not an observation:
only the entry of its effect is.

Never evidence: firmware variables, trace, fault counters, reply contents and
the model's own prediction. Trace, counters and replies are themselves under
test.

## Test levels

| Level | Shows | Cannot show |
| --- | --- | --- |
| L0 Static and build checks | No heap, recursion, stray state or second device access in a statement | Behavior |
| L1 Unit, GoogleTest | Boundaries of one function | Integration |
| L2 Model unit, GoogleTest | The model obeys its register contract | That the contract is right |
| L3 Directed, GoogleTest | Every witness and race | Unlisted sequences |
| L4 Random host, C++ | No mismatch in the explored sequences | Absence of defects |
| L5 Exhaustive small profile | Every interleaving of the reduced system | Behavior removed by the reductions |
| L6 CBMC | All inputs of a function within a bound | Anything beyond the bound or the harness |
| L7 RV32 | Compiled access order, budgets, restart at an instruction | Cycle timing, real interrupts |
| L8 Linux guest, pytest | A foreign driver accepts the device | Illegal input, exact replay |
| L9 Performance in virtual time | QOS-20 to QOS-22 | Hardware speed |

A pass at one level closes no obligation of another.

## Core and extended sets

Every witness and defect has a *Set* and a *Stage*. The Stage column decides in
which [stage](../plan.md) a row first runs. A core row stays part of all later
gates.

| Set | Size | Needed for |
| --- | --- | --- |
| C core | 147 witnesses and 69 defects for the core project, and 9 and 3 for the image update. Every rule has a core witness. Every check, race and rule family has a core defect | The gate of its stage and of every later stage |
| E extended | The rest | The campaign of stage 8. The [nightly and weekly jobs](../automation.md#ci-tiers) run and report it |

## Restart sweep

This central method tests SYS-01 and SYS-02 for every row of the [commit
rule](../spec/behavior.md#commit-rule).

1. Run the operation without a restart. Record its `N` device accesses, final state and acknowledgement.
2. For each `n` from 0 to `N`, run again and restart the CPU after access `n`. `n` = 0 is before the first access.
3. Tie the host stimulus to progress of the operation, not to time.
4. Wait for quiescence and compare.

| Compared for equality | Excluded, with its own expectation |
| --- | --- |
| Active settings, queue states, HOST_STATE, HOST_STATUS | TBL_GEN: one extra step for each repeated COMMIT |
| Guest memory, used rings, status bytes | CC_SEQ after a refetch |
| Policy, last `seq`, stored status and payload | `boot_id`, BOOT_COUNT, START_CAUSE |
| Number of acknowledgements: exactly one | Event ring, trace, record generation |
| Packet counters, if no frame was in flight | Q_RATE until the second allocation period, or until the first pass in the failed state. Ring positions of frames in flight |

With traffic each frame is checked against the generation that it held.

| Operation | Variants | Stage |
| --- | --- | ---: |
| Start sequence | Valid record, no record, third abnormal start | 4 |
| Control command | Every command, one OK and one ERR case. Idle and with an old generation held (TBL-03) | 4 |
| Host reset | All queues in RUN. One in each other state. DMA that never finishes | 4 |
| Queue start, stop, recovery | RX, TX and control queue. Finite and endless DMA | 4 |
| Mailbox | QOS_SET accepted and rejected, one query, RESTART | 6 |
| Rate update | One raise, one drop, a link rate drop | 6 |

IMG_ACTIVATE is the exception that [SYS-02](../spec/behavior.md#commit-rule)
names. It has its own witnesses.

**Pairs.** In the small profile all pairs (`n`, `m`) run if `N` ≤ 150, where `m`
counts accesses after the first restart. Otherwise each `n` is combined with `m`
= 0 to 31, the four accesses on each side of the commit, and 64 seeded values.
Triples: 1,000 seeded per operation.

**Cause.** Sweeps use start cause 2. Single restarts are repeated with causes 1
and
3. Longer chains with those causes reach HLT-04 and have their own witnesses.

**RV32 subset.** VLAN_ADD, QOS_SET, one host reset and the start sequence
restart after every instruction. Others: each within 200 of the commit, and
1,000 seeded.

## Exhaustive small profile

The explorer runs the native firmware. It saves and compares states only between
passes. Inside a pass, part of the firmware state is on the C call stack, so a
state saved there would be incomplete.

To reach a point inside a pass, the explorer restores the state before the pass
and runs the pass again with a recorded list of event choices, one for each
device access. It tries every enabled event at every access and checks INV-1 and
INV-2 there. The start sequence counts as a pass here. A CPU restart ends a pass.

Two states are the same if their *keys* are equal. The explorer builds the key from
registers that it reads with `peek`, from the record, and from the firmware state. It asks
neither the device model nor the firmware for one. The firmware state holds times and
counts that never repeat. `firmware_varying_words` lists them, and in the key each becomes:

| Kind | In the key | The explorer changes the word |
| --- | --- | --- |
| DUE | *Running* or *expired* | In every new state a running one becomes due 10 ms from now, and an expired one due now. *Expire* is an event of its own: the word becomes due now, and TIMER is raised |
| AGE | Left out | Its age becomes 0 in every new state |
| CYCLE | The remainder | No |
| NUMBER | Whether it equals CC_SEQ | No |

DMA operations never end by themselves (`DmaTiming::STUCK`), and `finish_dma` is an event.
So is `expire_coalescing`. Frames are 14 bytes long, so the limiter never holds one, and the
wire offers no choice.

How late something is belongs to no state. In a real run a sweep that is more than 10 ms late
is followed by the next one at once. Here that is a sweep and then *expire*. The loss of TIMER
is not injected. Without a fault it ends only with the watchdog, and here the age of the last
sweep never grows. TIME_US begins at 1,000,000 and CC_SEQ at 1, so a word that means nothing
and holds 0 is expired and not equal. An expired word alone is no duty of INV-3.

The trace is no part of a state. The number of its records is CYCLE with period 1, and a
comparison of states ignores where a record is written.

A word that is missing in the list makes the run endless, which is ERROR. A word that is in
it wrongly would hide states. So for 1,000 seeded pairs of states with equal keys and
different histories the explorer compares all successors. A difference fails the run.

| Kept as state | Reduced or removed |
| --- | --- |
| State, in-flight count 0 to 2, host-enable and waiting notification of each queue | Packet bytes. One tag per frame |
| Slot, bank, open transaction, generation held by each frame | Generation values. Only equality matters |
| RESET_REQ, DRIVER_OK, event and software-pending bits | Time. A deadline is *running* or *expired*. An expiry can happen at any later point |
| The firmware state structure of FWK-01, between passes | Trace, counters, rates, mailbox payload |

Runs: E1 control queue and one RX queue. E2 one RX and one TX queue with reset.
E3 the same with stop, enable and endless DMA. E4 the record commit with
arbitrary restarts, in stage 4. Limits: two restarts and three host changes per
path. RX queues are treated as symmetric. E1 is repeated once with the other
queue. E1 is built and measured first. If it reaches its limit, the reductions
are changed here before E2 is built.

| Invariant | Statement |
| --- | --- |
| INV-1 | No guest write or notification follows a reported reset, or a reported stop of that queue |
| INV-2 | Active settings are the old or the new set. Each chain is returned once or discarded once |
| INV-3 | From every reached state, with no further host change, the wanted state remains reachable and a pending command can complete. No cycle avoids this when DMA finishes or is forced |

A run that reaches its state or memory limit is ERROR. The report gives states,
transitions and depth. The result holds for the reduced system only.

## Bounded model checking

Each target runs on the source files with both profiles where sizes differ. A
target is expected to finish within a limit of 300 s. One that does not is
ERROR.

| Target | Assumptions and bound | Property | Not shown |
| --- | --- | --- | --- |
| Command validator | All commands of 2 to 312 bytes, any truncated command, any feature set | Verdict equals an independent rule table. No invalid access or wrap | That the table matches the specification. Complete commands of 313 to 4,096 bytes |
| MAC length check | Any two counts, any data length up to 4,094 bytes | OK exactly for 8 + 6(nu + nm), without a wrap | Copy of the entries |
| Settings edit, one target per command kind except MAC_TABLE_SET | A valid command and any old bank | The fields of this command get its values, all others keep theirs. Accesses stay inside the listed words | MAC_TABLE_SET edits. The random host and the sanitizers cover them |
| Record selection | Any content of both slots. Constant checksum | RET-01, and RET-03 for `valid`, `version` and `length` | Rejection by checksum |
| Record commit | Stopped after any number of writes. Constant checksum | The old or the new record is loaded, from the write order alone | Stops between instructions, several commits |
| Mailbox handler, one target per opcode | Any 256 bytes and any stored `seq` and `crc`. Arbitrary checksum result, stubbed policy check | The first failing check decides. The `seq` rules hold | Policy arithmetic, checksum, timing |

`ci/run.sh cbmc` runs the targets that exist, on the firmware and on the functions of
`tests/cbmc/samples`, correct and with one fault each. An access is invalid if it
leaves its object, so a read behind the bytes of a short command shows only if the
result depends on it. A wrap is a failure if the result is wrong.

No loop of the first three targets needs more than 312 rounds, so an unwinding limit
of 313 with unwinding assertions is complete. The stub of the device for the settings
edit holds one word at an address that is left open, and any value for the others.
With the complete bank as an array the target does not end within its limit.

Reconciler table, event selection and timer comparison are unit tests. The first
two enumerate all inputs, the third its boundary values. Bounded checking of the
allocator is [not tractable](../spec/references.md#feasibility-measurements).
Substitutes:

- All reserves with Σs ≤ `C`, all limits e from 1 to `C` + 1 and weights 1 to 3, for up to 4 queues, `f` = 1 and `C` ≤ 10. The inputs x and d act only through e.
- QOS-10 to QOS-12 on 10 million seeded cases, including `C` = 100,000,000.
- Comparison with exact rational filling. Each queue differs by at most 1 kbit/s.

## Random host

| Topic | Rule |
| --- | --- |
| Operations | Control commands, RX and TX bursts, ring damage, enable, disable, stop, resume, reset, link change, mailbox requests, faults, restarts, clock steps |
| Illegal share | Per seed 0, 10 or 30%. Classes: length, range, count near 2^32, unknown code, missing feature, wrong state, damaged ring |
| Families | Each seed switches off a random subset |
| State-aware weights | Table at capacity −1 or full: ×4 MAC_TABLE_SET one entry shorter or longer. Command waiting: ×4 reset, restart and stop. Queue STOPPING or ABORTING: ×4 enable and traffic. RSS on: ×4 pair change |
| Interleaving | At each device access the scheduler may apply any due or early event. Decisions belong to an operation ID |
| Extremes | 10% of seeds start with TIME_US, ring index, TBL_GEN or `seq` within 16 of a wrap |

| Set | Seeds | Steps per seed and profile |
| --- | --- | ---: |
| Change | 17, 31, 53, 71, 97, 131, 193, 257 | 20,000 |
| Qualification | The above and 263, 269, 277, 281, 293, 307, 317, 331, 347, 359, 373, 389 | 200,000 |
| Stress | 401 | 2,000,000 |

The qualification set needs at least 1,000 accepted and 1,000 rejected control
commands, 200 resets, 200 forced stops, 1,000 restarts, 100 notifications sent
at HALTED and 10,000 frames for each drop reason. Below a minimum it fails. A stage
applies the minimums of what exists in it. In stage 2 these are the commands and the
drop reasons LENGTH, LINK, MODE and VLAN.

In stage 2 the operations are control commands, frames, link changes, sets of
negotiated features, configuration reads, raised and lost events except a lost TIMER,
a held old generation and clock steps. A seed consists of episodes. Each begins with a
power-on and its own feature set, and ends with the shutdown below.

A replay file holds format version, engine commit, build ID, profile, concrete
operations, schedule decisions and a final state hash. Seed 17 runs twice in
separate processes. The register traces must be equal.

Shrinking cuts the tail, then removes operations, values and schedule decisions.
A step is kept only if the same check fails on the same field.

At the end the host stops new work and lets every deadline expire. Then nothing
is in flight, pending or waiting for a notification, both packet equations hold,
`TBL_OLDEST` = `TBL_GEN`, and every illegal command was explained.

## Reference model

It uses sets, maps and rational numbers, not register images. Its inputs are
host actions, packet bytes and restarts. It returns the *set* of legal outcomes:
old or new settings while a command is pending, exactly one afterwards.
Unspecified behavior maps to safety checks only and is counted separately.

## Continuous checks

| ID | Checks |
| --- | --- |
| CHK-ACK | One completion per command with the predicted status. With OK never before COMMIT or while TBL_OLDEST differs from TBL_GEN |
| CHK-BANK | At each CC_DONE, after CHK-ACK: active settings equal the one legal set, and TBL_GEN rose by 1 for OK and by 0 for ERR |
| CHK-CLASS | Outcome of each frame, recomputed from its bytes, link, features and the content of the bank that it held |
| CHK-RING | Validation result, return order, element before index, lengths, header, order functions of VHU-07 |
| CHK-CHAIN | Each fetched chain ends once |
| CHK-DMA | Writes only for live chains inside guest memory. None after stop, reset or FORCE |
| CHK-COUNT | Counter deltas and both packet equations |
| CHK-NOTIFY | Number, cause and time of notifications |
| CHK-QUEUE | Command equals the table for the state last read. An illegal one is explained by R11 or R13 |
| CHK-REG | Register, event, timer, limiter, transaction and sticky bit rules |
| CHK-TIME | Deadlines, early and late. Tolerance 100 µs for the 20 ms steps |
| CHK-LOOP | Served event, clear before read, accesses per pass |
| CHK-WINDOW | Each window word read at most once per execution |
| CHK-ALLOC | Q_RATE recomputed from observed registers and policy |
| CHK-RATE | Sum of rates after every write. Floor before START |
| CHK-PERF | Loop targets |
| CHK-HOST | Features, configuration space, vhost messages |
| CHK-MBX | Reply bytes, `seq` rule, single execution, commit before reply |
| CHK-REC | Loadable record after every write |
| CHK-EVENT | Events, counters and limits equal the injected faults |
| CHK-RESTART | Equality of the sweep. Allowed writes after a restart |
| CHK-TRACE | Trace and panic bytes equal observed actions |
| CHK-DIFF | Native and RV32 traces equal. Replay equal |
| CHK-MEM | Address and undefined-behavior sanitizers, guard words |
| CHK-BUILD | Symbols, call graph, module order, stack, access lint |
| CHK-COST | [Cost](../spec/firmware.md#computing-time) of each pass and of the start sequence in the RV32 build. The page `docs/timing.md` |
| CHK-REACH | INV-3, and the same as a time limit in L4 |
| CHK-IMG | Flash writes, boot choice, session replies |
| CHK-DRAIN | The shutdown conditions above |
| CHK-HARNESS | Trigger seen, minimum activity met, all checks sampled |

## Mandatory coverage

A bin counts only after all checks passed. Each needs 10 hits in L4 or a named
L3 witness.

| ID | Cross | Excluded and why |
| --- | --- | --- |
| X-01 | Command × {OK, wrong length, wrong value, wrapping count, missing feature}. One bin each for an unknown class and an unknown command | Wrong value of MAC_TABLE_SET, COAL_TX_SET and COAL_RX_SET: every value is legal. Wrapping count: only MAC_TABLE_SET has 32-bit counts. Missing feature of VQ_PAIRS_SET: no queue starts without MQ (HIF-03). Damaged rings are in X-08. 39 bins remain |
| X-02 | Command × {idle, old generation held, reset raised, restart, control queue stopping} | None |
| X-03 | Table fill {0, 1, capacity −1, capacity, capacity +1} × {unicast, multicast} | None |
| X-04 | Queue state × {stop, enable, reset, DMA completion, DMA stuck, restart} × {RX, TX, control} | DMA events in DISABLED and HALTED: nothing is in flight. The same for the control queue in ERROR: it looks at the next chain only when its one chain is back |
| X-05 | Queue state × six commands | None. 27 of 36 pairs are illegal by state. A race can lead to (HALTED, ABORT) and (HALTED, FORCE). No correct firmware issues the other 25, so their witness is W-QUE-09, which runs all 36 pairs on the device alone. START and RESUME also run without each guard |
| X-06 | {disable, enable, reset, automatic HALTED} between the last state read and each queue command (R11, R13) | Enable before START and RESUME: the queue is already enabled. Reset before RELEASE: only a reset leads to it. HALTED before START, STOP, RESUME and RELEASE: the state read is stable |
| X-07 | Drop reason × {RSS on, off} × {old, new generation} | LENGTH and LINK: decided before settings are used |
| X-08 | Ring error cause × {RX, TX, control} × {others in flight, none} | Control with others in flight: its limit is one chain (DEV-07) |
| X-09 | Coalescing {count, timer, both at once} × {RUN, STOPPING, ABORTING, ABORTING in a reset} | Count and both in ABORTING: no used entry is written there |
| X-10 | Restart point {before, inside, after commit, after acknowledgement} × commit table row | Commit for the rate row, acknowledgement for the queue and rate rows: they have none |
| X-11 | Allocation rounds 0 to 4 × remainder {0, 1, more} | In final round r the remainder is at most 4 − r. Zero rounds leave none |
| X-12 | Event served × {priority pass, rotating pass} × next higher event pending | FATAL has no higher event |
| X-13 | Mailbox check 1 to 8 × {new, repeated, wrong `seq`} | Checks 1 to 5 do not use `seq` for the result. One bin each |
| X-14 | Steering {RSS on, off with 1 to `P` pairs} × {TCP, UDP, other IP, no IP, tagged, fragment} | None |

For X-01 a command counts in a bin other than OK only if the named fault is its only
one. *Wrapping count* is a MAC_TABLE_SET whose length is right modulo 2^32 and wrong
without the wrap. *Wrong value* of RSS_CONFIG includes a wrong key length with
matching bytes.

| Command | OK | Wrong length | Wrong value | Wrapping count | Missing feature |
| --- | --- | --- | --- | --- | --- |
| PROMISC, ALLMULTI, MAC_ADDR_SET, VLAN_ADD, VLAN_DEL, RSS_CONFIG | 6 | 6 | 6 | | 6 |
| MAC_TABLE_SET | 1 | 1 | | 1 | 1 |
| VQ_PAIRS_SET | 1 | 1 | 1 | | |
| COAL_TX_SET, COAL_RX_SET | 2 | 2 | | | 2 |

These are 10 + 10 + 7 + 1 + 9 = 37 bins, and 2 for the unknown codes. For X-03 the
fill is the count in a MAC_TABLE_SET that returns OK. In the small profile 1 is also
capacity − 1, and one command counts in both bins.

Line and branch coverage is reported separately. Each uncovered branch gets a
disposition. No percentage closes the plan.

## Linux guest

The guest confirms layouts, feature bits, reload, pause, link changes and
traffic across restarts with the stock 6.8 driver. It sends no illegal requests,
its timing is not repeatable, and its [single interrupt
vector](../spec/host-interface.md#vhost-user-mapping) hides lost notifications.
RNG-03 and the COA rules get no credit here. A guest failure is reproduced in L3
or L4, or stays open.

## Performance

Primary profile, frames of 1,518 bytes, period 1 ms, DMA latency 1 to 4 µs.
Period 0 is the first allocation after the last START. An unsaturated queue gets
`floor(load × (950 + r) / 1000)` in each period, `r` uniform in 0 to 100 from
the seed. Frames are evenly spaced and the byte remainder is carried over. A
frame that finds no free descriptor is dropped by the source and still counts as
load.

Policy X is the one of the [bandwidth examples](../spec/qos.md#worked-examples).
Rates are in kbit/s. `sat` means saturated.

| ID | Policy and loads, queues 0 to 3 | Ideal allocation |
| --- | --- | --- |
| P1 | Defaults. 2,200,000 three times, sat | 2,475,000 three times, 2,575,000 |
| P2 | X. 1,500,000, sat, sat, sat | 1,687,500 · 2,440,755 · 4,871,745 · 1,000,000 |
| P3 | X. All sat | 3,745,118 · 1,754,882 · 3,500,000 · 1,000,000 |
| P4 | w = 255, 1, 8, 1, queue 3 m = 1,000,000. sat, sat, 3,000,000, 800,000 | 8,771,242 · 44,124 · 284,634 · 900,000 |
| P5 | x = 2,000,000 and 3,000,000 on queues 0 and 1. sat, sat, 1,000,000, 2,000,000 | 2,000,000 · 3,000,000 · 1,125,000 · 2,250,000 |

| Target | Rule |
| --- | --- |
| QOS-20 | P3 with queue 0 idle until period 10, then saturated 0, 1, 500 or 999 µs after the tick. Q_RATE of queue 0 ≥ 2,000,000 after the second following allocation |
| QOS-21 | P1 to P5. All 10-period windows that start at periods 20 to 115. Every queue within 500,000 of what it should send |
| QOS-22 | P1 to P4. Same windows. Total ≥ 8,700,000 |

Every window of every change-set seed must pass. The report gives the worst
window and the relative error, because 5% of `C` hides errors of small queues.
As a control, fixed rates of `C`/4 must fail P4.

## Closure

These points close stage 8. Each open row or bin may instead have a written
disposition. Image update rows count only for stage X.

1. Every rule in `trace.csv` has an executed witness.
2. All witnesses pass in both profiles where they apply, and in RV32 where listed.
3. The sweep, E1 to E4 and the CBMC targets are complete.
4. The qualification seeds pass their minimums with no open failure.
5. Every planted defect meets the [qualification rules](detectors.md#qualification-rules).
6. Every coverage bin is hit or excluded above.

A disposition is one of: *covered later* with a test ID, *excluded* with a
reason from the specification, or *specification question*. "The generator does
not produce it" is no reason. A point without a disposition blocks closure.

| Allowed statement | Requires |
| --- | --- |
| Exhaustively explored | L5 complete, with the reductions stated |
| Checked for all inputs up to a bound | L6, with bound and assumptions |
| No mismatch in N steps | L4, with seeds and commit |

The project as a whole is never called proved or verified.

## Blind defects

After stages 4 and 6, someone who has not seen the checks plants ten defects of
their own choice. The complete set of checks runs once on each. The report names
every defect and what found it. The result is a measurement and not a gate. Each
defect that was missed leads to a new check.

## Stopping rules

- Three failed repairs of the same failure signature stop the work on it. The bug file then asks a specification question or proposes a smaller design.
- A coverage bin that stays empty after two changes of the generator gets a directed witness.
- A failure found by fuzzing, mutation or a blind defect always adds a permanent check.
