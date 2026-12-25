# Stage 2: verification

Freeze what stage 2 must do before its firmware and device model exist. Read the
[common rules](README.md) first. Extended rows run too, but only core rows close the
gate.

## Scope

| Kind | Rows |
| --- | --- |
| Core witnesses | W-CTL-01, 03, 06, 07, 08, 16, 17, 19, 22, 29, W-SET-01, 18, 21, 22, W-LOP-04 |
| Extended witnesses | W-CTL-02, 04, 05, 09 to 15, 18, 20, 21, 23, 25 to 28, 30, 31, W-SET-02, 09, 11 to 14, 19 |
| Core defects | F-01, F-03, F-04, F-42, F-49, F-79, F-81, F-112, M-09 |
| Extended defects | F-02, F-05 to F-08, F-50 to F-53, F-59, F-82, F-95, F-96, F-113, M-08, M-27, M-28, M-40, M-43, M-44, M-52, M-56, R-01, R-08 |
| Bounded checks | Command validator, MAC length check, settings edit for the nine commands other than MAC_TABLE_SET |
| Gate | [X-01 and X-03](../verification/plan.md#mandatory-coverage), and all of the above that is core |

Not in scope: delivery, rings, counters, host reset, restart of the CPU as an
operation of the random host, MAC_TABLE_SET as a bounded check of the edit.

## Rows to add first

Two paths of stage 2 have no row before the queues exist: a frame that spans a COMMIT,
and a command that waits. Add these rows to the [witnesses](../verification/witnesses.md):

| ID | Set | Stage | Rules | Stimulus | Expected | Neighbor |
| --- | --- | --- | --- | --- | --- | --- |
| W-SET-21 | C | 2 | RXC-02, CTL-02, CTL-03, CCX-06, LOP-05 | RSS on with the table above. RSS_CONFIG with all entries 0 commits g + 1. F3 starts 0.1 before COMMIT, and its classification takes 200. Second case: 20 ms, and the TABLE events of COMMIT and of the end are both lost | F3 goes to virtqueue 6. TBL_OLDEST = g and no CC_DONE until it ends, then one CC_DONE with OK. Second case: a sweep in between sets nothing, and the one after the end does. CC_DONE within 15 ms of the end | F3 starts 0.1 after COMMIT: virtqueue 0, and CC_DONE in the pass of the COMMIT |
| W-SET-22 | C | 2 | TBL-03, CCX-01, CCX-02 | An old generation is held when VLAN_ADD 5 arrives. LINK change 500 later, release after 1,000 | No write to TBL_CTL while it is held. The LINK event is served. Then BEGIN, COMMIT and one CC_DONE. ERR_STICKY stays 0, and no window word is read twice | Nothing held: BEGIN in the first CTRL pass |

In the [detectors](../verification/detectors.md) replace four rows and add F-112 and
F-113:

| ID | Set | Stage | Rules | Change | Trigger | Detector | Level | Neighbor, defect active | Wrong alarm |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| F-07 | E | 2 | CTL-02, CTL-17 | CC_DONE without waiting for TBL_OLDEST | W-SET-21 | CHK-ACK: TBL_OLDEST differs at CC_DONE | L3, L4 | No frame held | CHK-CLASS, one delivery later |
| F-79 | C | 2 | SYS-07, CTL-12 | Copy loop stores nm entries before the capacity test | W-CTL-06 | CHK-REG: write to an unlisted offset | L3, L4 | nm 32 | CHK-BANK |
| F-81 | C | 2 | TBL-03, SYS-02, R9 | BEGIN without a test of TBL_OLDEST | W-SET-22, from stage 4 on also W-SET-17 | CHK-REG: BEGIN refused | L3, L4, L5 | No frame held | CHK-RESTART |
| F-112 | C | 2 | SYS-07 | The copy of a MAC_TABLE_SET takes every entry and ignores the size of the copy | W-CTL-08, nu 681 | CHK-MEM | L3, L4 | W-CTL-05 with 298 bytes | CHK-LOOP: access count |
| F-113 | E | 2 | LOP-05 | The sweep compares TABLE with the last service only, also while a command waits | W-SET-21, second case | CHK-TIME: TABLE not served after the sweep | L3 | One of the two events lost | CHK-ACK stays silent, because no CC_DONE is written |
| M-09 | C | 2 | RXC-02, CTL-03 | Bank is read again at delivery for the RSS table | W-SET-21 | CHK-CLASS | L2, L4, L5 | Same table in both banks | CHK-DMA |

F-79 writes to an unlisted offset, so CHK-REG sees it before CHK-MEM can. F-112 gives
CHK-MEM a core defect again. F-07 and F-81 break code that exists from stage 2 on.

`trace.csv` then has these rows:

```text
SYS-07,W-RNG-11 W-CTL-02 W-CPU-12 W-MBX-16,CHK-MEM CHK-REG,F-79 F-112,L3 L4 L6 L7
CTL-02,W-SET-03 W-SET-04 W-SET-07 W-SET-21,CHK-CLASS CHK-HARNESS CHK-ACK,R-03 F-07,L3 L4
CTL-03,W-SET-01 W-RAC-08 W-SET-21,CHK-BANK CHK-CLASS CHK-REG,M-09 M-51,L2 L3 L4 L5
CTL-12,W-CTL-05 W-CTL-06,CHK-ACK CHK-BANK CHK-REG,F-50 F-79,L3 L4 L6
RXC-02,W-SET-01 W-SET-02 W-SET-21,CHK-CLASS,M-09,L2 L3 L4 L5
TBL-03,W-SET-17 W-RAC-17 W-SET-22,CHK-REG,F-81 M-51,L2 L3 L4 L5
LOP-05,W-QUE-11 W-LOP-06 W-LOP-10 W-LOP-12 W-LOP-14 W-UPD-19 W-LOP-17 W-LOP-18 W-SET-21,CHK-TIME CHK-LOOP CHK-IMG,F-45 F-105 U-15 F-110 F-111 F-113,L3 L4 L7
CCX-01,W-CTL-07 W-SET-22,CHK-WINDOW,F-42,L3 L4 L6
CCX-02,W-SET-03 W-SET-22,CHK-LOOP,F-58,L3 L4
CCX-06,W-SET-06 W-SET-20 W-SET-21,CHK-ACK,F-93,L3 L4
```

The sizes become 136 core witnesses and 68 core defects in the
[plan](../verification/plan.md#core-and-extended-sets) and in the self-test that
counts them, and 298 and 207 rows in the README.

## Deliver, in this order

1. The rows above, then a freeze commit `docs/verification/stage-2.md`, in the form of [stage 1](../verification/stage-1.md): the literal bytes of each command and frame, the expected entries, the allowed freedom and the neighbor. A table holds the limit of every kind of stimulus with its source in `docs/spec`, and every frozen stimulus is compared with it before the commit (decision 30).
2. The reference model in `host/reference`: settings as sets, maps and numbers, legal outcomes of a command, classifier. Its cases come from the witnesses. The hash is tested with the [published vectors](../verification/witnesses.md#conventions).
3. The checks CHK-ACK, CHK-BANK, CHK-CLASS, CHK-WINDOW, and the additions to CHK-LOOP, CHK-REG, CHK-TRACE, CHK-HOST, CHK-TIME and CHK-HARNESS. Each has hand-written records that pass and that fail, in `gcc`, `clang` and `sanitize`.
4. The rows in `tests/directed`. Until qualification they run in the preset `candidate` only, and report `NOT_RUN` while the parts of stage 2 are missing. The libraries of stage 1 exist already, so their presence says nothing. Use the CMake target property `NIC_STAGE`, which is 2 on `firmware`, `model` and `machine` when their part is complete. A missing property means 1.
5. An interface in `host/` for the random host, before it starts: how it steps the reference model and the checks, and how it reads the bins of X-01 and X-03. Counting belongs to you.
6. The bounded checks in `tests/cbmc` with the script that runs them. Write them from `interface/firmware_units.h`. Try them on small functions of your own, correct and faulty, in that directory. The faults include a length in 32 bits, `max_tx_vq` as the limit of an entry, `mask + 1` in 16 bits and a truncated command without CTRL_RX.
7. In `lint`: `interface/settings.h` equals the table of the settings window. In `static`: no base of that header outside `hal`.

## Rules for the checks

- CHK-ACK judges the write of CC_DONE first, then CHK-BANK. So a wrong status is reported as a wrong status, although the bank changed before it.
- CHK-BANK reads the bank with `active_word`, and ignores words that are [no settings](../spec/device-interface.md#settings-bank). A value out of range is its business and no fault of the device.
- CHK-CLASS uses the content of the bank that the frame held, taken with `active_word` at power-on and after each COMMIT. So it judges the classifier, and CHK-BANK judges the firmware.
- CHK-WINDOW counts per execution. A new one starts with the next CPU start or the next CC_SEQ.
- The checks of stage 1 stay. One must learn a rule: while a command waits, the sweep expects TABLE to be *not equal*, and not the value of the last service. Without this it reports a fault where the firmware is right.
- **W-RAC-12.** The frozen row accepts one more answer in the last run, because stage 1 has no CC_DONE. In stage 2 this would hide a double answer or a missing one. For the command `ff ff` require exactly one CC_DONE, number 1, status 1, in the first run that reads FULL. The next run must follow, read the empty slot, and write only the clear and WDOG_FEED. The row already runs in CI, so `NIC_STAGE` decides which rule holds until the firmware of stage 2 is merged. MBOX keeps the old rule until stage 6.
- No early end of a test may skip a check. A test asserts its trigger, that all its checks saw their entries, and that the record ends with `closed`, also when an earlier expectation has failed.
- F-05 and F-01 commit before they answer. Their rows must show CHK-ACK as the first failure.
- W-LOP-04: *frozen* means that `before` and `after` do nothing and no frame is in classification.

## Freedoms that a check must accept

- the order of the window reads, which entries behind the copy of 312 bytes are read, and bytes of a word behind the command
- the order and number of settings writes between BEGIN and COMMIT, writes of an unchanged value, and any value in a word that is no setting
- extra reads of CC_STATE, CC_SEQ, TBL_GEN, TBL_OLDEST and of the settings window
- where the [bounds](#bounds) leave room, the number of accesses
- a CTRL pass that finds the slot empty after an answer

## Bounds

| Case | Arithmetic |
| --- | --- |
| MAC_TABLE_SET, nu 16, nm 32 | 10 + 48 · 6 = 298 bytes, 75 words. 96 entry writes, 2 counts, RX_MODE read and written, BEGIN, COMMIT. With loop, slot and trace about 196 accesses |
| nu 52, nm 32 | The two counts and 32 entries of 6 bytes at an unaligned start: at most 52 words. 64 entry writes. Below 256 |
| RSS_CONFIG, `T` 128 | 2 + 11 + 256 + 40 = 309 bytes, 78 words. 32 table, 10 key and 2 other writes. About 143 accesses |
| Copy | 312 bytes are 78 words. A MAC_TABLE_SET of 313 bytes or more has at least 51 entries, so one of its lists overflows and is not stored |
| nu 681, 682 | 10 + 681 · 6 = 4,096. 10 + 682 · 6 = 4,102 |
| Second count | Window byte 6 + 6 · nu: 306, 312, 318 for nu 50, 51, 52. For nu 50 it ends in word 77, which also holds the first two bytes of an entry |
| Unwinding | 312 rounds, limit 313 |

## Checked by

The rows cannot pass yet. READY means: frozen, all self-tests green, `NOT_RUN`
shown, the bounded checks right on the samples and within 300 s each, and no
forbidden file opened.
