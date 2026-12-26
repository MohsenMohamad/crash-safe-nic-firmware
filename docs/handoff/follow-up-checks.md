# Follow-up of stage 2: checks of the computing time

Make the frozen checks follow the new rotation and the time limit. Read the [common
rules](README.md) first. You have the rights of *Verification* in its table. Start
when the contract of step 2f and the RV32 runs of step 2e are on `main`.

## First pull request: both rules, chosen by the firmware

The merged firmware still rotates every 16th pass, and its two longest commands are over
100 µs. The CMake target property `NIC_ROTATION` of `firmware` therefore chooses the
rule. Missing means 16 and the old expectations. The value 4 means 4 and the new ones.
Any other value is an ERROR. The checks take nothing else from the firmware. Each rule
is as strict as today: with 16 a rotation of 4 fails, and with 4 one of 16 fails.

Deliver in it:

1. The new rows below, in `witnesses.md`, `detectors.md` and `stage-1.md`, with the cause of the change.
2. The switch in every place that knows the period: `host/checks/spec.hpp` and what uses it, `tests/directed/order_test.cpp`, `gate_test.cpp`, `tests/checks/loop_test.cpp`, `tests/rehearsal/program.cpp` and `units.cpp`, `host/random/tests/stand_in.cpp`. The self-tests and the rehearsal run with both rules.
3. In the job `rv32`: the cost of each pass, the page `docs/timing.md` in its [format](../automation.md#computing-time), its comparison, and the limits of [LOP-04 and STA-02](../spec/firmware.md#computing-time). A cost over the limit is shown at once and fails the job only with the property. The comparison of the page and STA-02 apply at once.
4. Samples: an image with a pass of cost 10,000 passes and one of 10,001 fails, the same for a start sequence of 1,000,000 and 1,000,001. A page with one changed number and one with a missing row fail.
5. Recordings that contain at least the inputs under [Longest passes](#longest-passes).

## Second pull request, after the firmware

Remove the rule for 16 and the property, also from `firmware/CMakeLists.txt`. This one
line is the only change in `firmware/`. The limit then applies without a condition.

## New expected values

Every value follows from [LOP-01 and LOP-02](../spec/firmware.md#loop). Work each out again.

| Row | New |
| --- | --- |
| Clear start, W-LOP-01 with its neighbor | The same order of events. Runs 4, 8, 12 and 16 rotate now. In the clear start run 4 serves CTRL and run 8 serves LINK, so the rotation begins with FATAL again |
| W-LOP-02 L1 | Runs 4, 8, … rotate. All eight pending, runs 1 to 32: run 4 · `k` gives `k` − 1, the others 0. One event left out: each other within 28 runs |
| W-LOP-02 L3 | Run 4 · `k` serves `k` − 1 for `k` = 1 to 8. The other 24 runs serve FATAL. Run 12 writes QUEUE_PENDING := `0x1FF`. Neighbor after run 8, only QUEUE and LINK: run 12 QUEUE, 16 LINK, 20 QUEUE, 24 LINK, all others QUEUE |
| W-LOP-02 three | Runs 12, 16, 20, 24 serve 2, 5, 6, 2, all others 2 |
| W-LOP-03 | TIMER is served within 12 runs |
| Longest wait of the gate | HOST to LINK exactly 32 runs at the longest, FATAL 2. No wait is longer than 0.85 ms of virtual time |
| W-LOP-13 | Each within 36 passes. Eight events: 32 |
| W-LOP-05 | Cost of each pass at most 100 µs, instead of 20,000 instructions. W-LOP-04 and the control commands move to this step, W-LOP-15 stays in stage 6 |
| F-37 | First failure in W-LOP-02 three at run 16: QUEUE for TIMER |
| F-98 | Already the clear start fails: run 4 serves LINK for CTRL. Its neighbor *only LINK* begins with a clear start and fails too, so it needs another one |

Add a defect for LOP-02 that rotates every 5th pass, and one for LOP-04 that makes a
pass too expensive without another access. Run all planted defects of stages 1 and 2 with
the new rule, because the order of events is a part of some triggers.

## Bounds

| Bound | Arithmetic |
| --- | --- |
| 3.3 ms | The bit is set in pass `r`, and pass `r` + 32 serves it: less than 33 passes · 100 µs |
| 0.85 ms | 33 · 256 accesses · 0.1 µs = 844.8 µs |
| Instructions left | 10,000 − 10 · accesses: 7,440 at 256, 8,040 at 196, 8,570 at 143 |
| 15 ms | 10 + 3.3 until the sweep, and its pass: 13.4 ms |
| 35 ms | 20 + 10 + 3.3 + 0.1 = 33.4 ms |
| 155 ms | Last feed at most 50.1 ms after the last sweep, watchdog 100 ms, and the lost event is due at least 6.7 ms after this sweep: 143.4 ms |
| QRC-03, RST-05 | 40 + 5 · 3.4 = 57.0 of 60 ms. 20 + 5 · 3.4 = 37.0 of 40 ms. 3.4 is one wait and the pass that ends it |
| CCX-04 | 2 · 3.4 = 6.8 ms. 3.2 ms are left for the frames that hold a generation |
| CCX-05 | 20 + 10 + 2 · 20 + 7 · 3.4 = 93.8 of 95 ms |
| MBX-06 | 6 · 3.3 = 19.8 of 20 ms |
| Deadline tolerance | The firmware reads the time and acts in the same pass, so at most 100 µs lie between |

## Longest passes

Measured on `9dd6b6f` with the pinned compiler, as a claim to check. All commands return
OK, and nothing holds an old generation unless the row says so.

| Input | Instructions | Accesses | Cost µs |
| --- | ---: | ---: | ---: |
| RSS_CONFIG, `T` 128 | 11,309 | 143 | 127.39 |
| MAC_TABLE_SET, nu 16, nm 32 | 10,682 | 196 | 126.42 |
| MAC_TABLE_SET, nu 18, nm 32 | 9,503 | 167 | 111.73 |
| RSS_CONFIG that waits in step 5: its CTRL pass | 9,519 | 139 | 109.09 |
| MAC_TABLE_SET, nu 16, nm 32, waits in step 4: its TABLE pass | 6,087 | 116 | 72.47 |
| Sweep that finds nothing | 618 | 35 | 9.68 |
| QUEUE, all nine | 438 | 23 | 6.68 |
| Start sequence with an invalid trace header | 2,694 | 16 | 28.54 |

A rotating run that has to search all eight events needs 28 instructions more than an
ordinary one that serves CTRL, and 21 more than one that serves TABLE. The rows include it.

FATAL, HOST, MBOX and LINK are below 4 µs, and an idle pass is 0.93 µs. The recordings
also need a sweep that finds every event lost, and the pass after a failed hardware check.

## Checked by

All jobs, on the merged firmware without the property. Then once more with a copy of the
firmware that has the property and still rotates every 16th pass: LOP-02 and the limit
must fail there. READY names both runs.
