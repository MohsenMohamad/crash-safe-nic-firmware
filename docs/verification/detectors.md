# Detector qualification

A check that has never failed is not evidence. Each planted defect below must
make one named check fail, at a known trigger, for the expected reason. Defects
are patch files applied to a temporary copy. The product source has no defect
switches. Checks are defined in the [plan](plan.md#continuous-checks), scenarios
in [witnesses](witnesses.md).

*Set* is C for the core defects that a stage gate needs and E for the extended
defects of the campaign. *Stage* is the [stage](../plan.md) in which the row
first runs. The [plan](plan.md#core-and-extended-sets) defines the sets. A race
number such as R4 names a row of the [race
table](../spec/device-interface.md#races).

## Qualification rules

1. The clean tree passes the witness and its neighbor.
2. With the defect, the trigger is recorded by the observer. A run without the trigger is a failure of the qualification.
3. The *intended* check fails first, on the expected field, at the first access or event where the difference is visible.
4. The legal neighbor passes with the same defect still active. This shows that the check does not fire on every use of the feature.
5. An unrelated alarm, crash, timeout or tool error is a failure of the qualification, even if the defect is "found".
6. If another check fires earlier, the witness is changed or the table is corrected with a reason. The defect is never dropped.
7. A defect with level L4 is found in 20 of 20 seed batches of 20,000 steps. A miss is repaired in the generator, the check or the coverage.
8. After detection, the intended check is disabled and the run is repeated. The report lists which other checks still find the defect.
9. The defect list and the intended checks are frozen before the first campaign.
10. *Masked* means that a more direct check is switched off for this run only, so that the named check has to decide.

## Rows that the mutation run replaces

From stage 3 on, the [mutation run](../handoff/stage-3-qualification.md#mutation-run) stands
for the extended rows below. Their change is one operator, one constant, one condition, one
statement left out or two exchanged. They get no patch, and rules 2 to 8 do not apply.
Instead the run must contain the change, and the check in the column *Detector* must find it.

| Stage | Replaced |
| ---: | --- |
| 3 | F-14, F-15, F-18, F-88, M-01, M-02, M-04, M-13, M-19 to M-26, M-29, M-30, M-37 to M-39, M-42, M-46, M-47, M-55, M-58, M-59, M-61, M-63 |

Every core row stays planted by hand, and so do F-58, F-64, F-74, F-107, M-17, M-45, M-48,
M-60, M-62 and M-65. They change a structure, a moment or an order between two parties, as
real mistakes in races and restarts do. The contract of a later stage adds its line here.

## Firmware defects

*Wrong alarm* names a check that could fire first or instead. It must not
decide.

| ID | Set | Stage | Rules | Change | Trigger | Detector | Level | Neighbor, defect active | Wrong alarm |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| F-01 | C | 2 | CTL-18, CTL-01 | Length of MAC_TABLE_SET computed in 32 bits | W-CTL-03 | CHK-ACK | L3, L4, L6 | W-CTL-01 | CHK-MEM, if the count is also used in a copy |
| F-02 | E | 2 | CTL-11, CTL-10 | Unicast limit test accepts one entry too many | nu = capacity + 1 | CHK-BANK: overflow bit | L3, L4 | nu = capacity | CHK-MEM |
| F-03 | C | 2 | CTL-01, CTL-20 | RSS key and table are written and committed before `key_length` is checked | W-CTL-17, key length 39 | CHK-BANK | L3, L4 | Key length 40 | CHK-ACK: status is still ERR, so it must stay silent |
| F-04 | C | 2 | CTL-20 | RSS entries compared with `max_tx_vq` | W-CTL-16, the Linux case | CHK-ACK | L3, L4, L6 | Same entries with `max_tx_vq` 4 | CHK-CLASS |
| F-05 | E | 2 | CTL-20, CTL-18 | `mask + 1` in 16 bits, power-of-two test accepts 0 | Mask 65,535 with length for `T` = 0 | CHK-ACK | L3, L6 | Mask 127 | CHK-MEM |
| F-06 | E | 2 | CTL-16 | VQ_PAIRS_SET leaves RSS on | W-CTL-18 | CHK-BANK | L3, L4 | RSS already off | CHK-CLASS, one frame later |
| F-07 | E | 2 | CTL-02, CTL-17 | CC_DONE without waiting for TBL_OLDEST | W-SET-21 | CHK-ACK: TBL_OLDEST differs at CC_DONE | L3, L4 | No frame held | CHK-CLASS, one delivery later |
| F-08 | E | 2 | CTL-13 | A command longer than the window sets only the unicast overflow bit | nu 682 | CHK-BANK: bit 3 | L3 | nu 681, which needs only this bit | None |
| F-09 | C | 3 | CCX-03, RST-04, R6 | No check of slot and number before CC_DONE | W-RAC-06 | CHK-ACK: write to an empty slot | L3, L5 | Command without a reset | CHK-EVENT: MISUSE with bit 3 |
| F-10 | C | 4 | SYS-02, CTL-04, R7 | At start a FULL slot is answered with ERR | W-RAC-07 | CHK-RESTART: status differs | L3, L4 | Restart with an empty slot | CHK-TIME |
| F-11 | C | 1 | DEV-05, R12 | LINK handler reads LINK_STATE first and clears the bit afterwards | W-RAC-12 LINK, change after the clear | CHK-LOOP: order | L3, L4 | MBOX handler with the correct order | CHK-EVENT: LOST_EVENT up to 10 ms later |
| F-12 | C | 3 | QRC-01, DEV-01 | Deadline test `TIME_US >= deadline` without sign rule | W-LOP-10 | CHK-QUEUE: ABORT too early | L1, L3 | Same stop at TIME_US 1,000,000 | CHK-CHAIN |
| F-13 | C | 3 | QRC-01, QRC-03 | STOPPING with wanted RUN has no deadline | W-QUE-07 | CHK-TIME | L3, L5 | W-QUE-06 | CHK-DRAIN at the end of the run |
| F-14 | E | 3 | QRC-01 | ABORT after 10 ms | W-QUE-02, released at 19,899 | CHK-QUEUE: ABORT at 10 ms | L3, L4 | Released at 5,000 | CHK-CHAIN |
| F-15 | E | 3 | HRS-01 | RESET_DONE without the TBL_OLDEST condition | W-RST-02 | CHK-BANK: RESET_DONE | L3 | W-RST-01 | CHK-DMA |
| F-16 | C | 3 | RST-03, HRS-01 | DEFAULTS committed before the control queue is aborted | W-RAC-14 | CHK-BANK at DEFAULTS | L3, L5 | Reset with an empty slot | CHK-ACK |
| F-17 | C | 3 | RST-03 | Reset clears each field itself and forgets coalescing of virtqueue 7 | W-RST-01 | CHK-BANK: one field | L3, L4 | Coalescing of virtqueue 7 already 0, 0 | CHK-NOTIFY |
| F-18 | E | 3 | QRC-04 | START before Q_RATE is written | W-QUE-01 | CHK-RATE | L3 | RX queue start | CHK-ALLOC |
| F-19 | C | 6 | QOS-14 | Rates written in index order | W-QOS-17 | CHK-RATE at the first write | L3, L4 | Reverse change of W-QOS-17 | CHK-PERF |
| F-20 | E | 6 | QOS-04 | `sent` uses 1,000 µs instead of the measured time | W-QOS-12 | CHK-ALLOC | L3, L4 | Elapsed exactly 1,000 | CHK-PERF |
| F-21 | C | 6 | QOS-04 | Bytes × 8,000 in 32 bits | More than 536,870 bytes in a period | CHK-ALLOC | L1, L3 | 125,000 bytes | CHK-PERF |
| F-22 | C | 6 | QOS-11 | Round test uses `<` instead of `≤` | W-QOS-03 | CHK-ALLOC: a above e by 1 | L1, L4 | d of queue 0 one higher | CHK-RATE stays silent |
| F-23 | C | 6 | QOS-03 | Reserves scaled as s × `C` / Σs, then raised to `f` | W-QOS-10: 999,706 + 3 × 976 = 1,002,634 at `C` = 1,000,000 | CHK-ALLOC | L1, L3 | Σs ≤ `C` | CHK-MEM, if L wraps |
| F-24 | E | 6 | QOS-10 | Remainder units are not given | W-QOS-02 | CHK-ALLOC: sum 10,240 | L1, L4 | `C` = 10,240 | CHK-PERF |
| F-25 | E | 6 | QOS-20 | Q_THROTTLED is ignored in the demand | W-QOS-20 | CHK-ALLOC at the first throttled period | L3, L9 | Queue below its limit | CHK-PERF |
| F-26 | E | 6 | QOS-04, SYS-04 | First sample after a start uses Q_BYTES as a difference | W-CPU-05 | CHK-RESTART: Q_RATE write in the first period | L3, L4 | First cold start with Q_BYTES 0 | CHK-ALLOC |
| F-27 | C | 4 | RET-03 | Load checks `valid` but not `crc` | W-RET-05, one body bit changed | CHK-REC | L1, L3 | W-RET-01. The sweep alone cannot find this defect, because `valid` is written last | CHK-ALLOC |
| F-28 | C | 4 | RET-02 | Target is always slot A | Second commit, restart at k = 1 | CHK-REC: newest record destroyed | L3, L5 | First commit | CHK-RESTART |
| F-29 | E | 4 | RET-01 | Generation compared as unsigned | W-RET-02 | CHK-REC | L1, L6 | Generations 1 and 2 | CHK-MBX |
| F-30 | C | 6 | MBX-04 | Policy and reply saved in two commits | Restart between them | CHK-MBX: loadable record with the new policy and the old `seq` | L3, L7 | Query command, one commit | CHK-RESTART stays silent, because the second run gives the same policy |
| F-31 | E | 6 | MBX-05, SYS-01 | Reply published before the commit | QOS_SET, restart after MB_DONE | CHK-MBX: order | L3 | HELLO, which needs no commit | CHK-RESTART |
| F-32 | E | 6 | MBX-03 | E_ARG does not consume `seq` | W-MBX-08 | CHK-MBX | L3, L4 | Status 0 | None |
| F-33 | E | 6 | MBX-02 | Opcode checked before version | W-MBX-07 | CHK-MBX: status 4 instead of 3 | L3, L6 | Only one of the two wrong | None |
| F-34 | E | 6 | MBX-01 | Stored reply returned with the old `boot_id` | W-MBX-03 | CHK-MBX | L3 | Repeat without a restart | None |
| F-35 | E | 4 | HLT-04 | Unused start times of 0 count as abnormal starts | W-HLT-04 | CHK-EVENT: FW_STATE 2 | L3 | First abnormal start at TIME_S 100 | CHK-TIME |
| F-36 | E | 1 | LOP-06 | Watchdog fed without looking at the sweep age | W-LOP-07 | CHK-TIME | L3 | TIMER works | CHK-ALLOC, because periods stop |
| F-37 | C | 1 | LOP-02 | Rotating pass serves the pending event with the lowest number, like every other pass | QUEUE, TIMER and MBOX pending all the time | CHK-LOOP: pass 16 | L1, L3 | Only QUEUE pending | CHK-TIME: watchdog |
| F-38 | E | 4 | QRC-02 | ERROR is reported in every sweep | W-QUE-08 | CHK-EVENT | L3, L4 | Host stops the queue within one sweep | None |
| F-39 | C | 4 | EVT-01 | EVT_HEAD raised before the entry is written, only for event type 4 | W-QUE-08 | CHK-EVENT: order | L3 | Event type 1 | CHK-RESTART |
| F-40 | C | 4 | SYS-03, STA-01 | Start stops and starts every queue | W-CPU-03 | CHK-RESTART: Q_CMD write | L3, L4, L8 | Power-on start, where START is expected | CHK-CHAIN |
| F-41 | E | 6 | HLT-06, LNK-01 | LNK-01 runs in the failed state | W-HLT-05, link change | CHK-EVENT | L3 | No link change | CHK-NOTIFY |
| F-42 | C | 2 | CCX-01 | Count word is read again after validation | W-CTL-01 | CHK-WINDOW | L3 | VLAN_ADD, one word | CHK-MEM only if the window is made to change |
| F-43 | C | 7 | FWK-02, BEH-02 | A plain `char` table entry is compared with 0 | Entry `0x80` in the class table | CHK-DIFF | L7 | Entry `0x7F` | CHK-ACK in one build |
| F-44 | C | 1 | FWK-01 | Last feed time kept in a file-scope variable | W-FWK-01 | CHK-BUILD | L0 | Constant table | CHK-RESTART in the native build |
| F-45 | E | 1 | LOP-05 | Sweep reads the pending bit before the level | Level and bit change between the two reads | CHK-LOOP | L3 | Quiet level | CHK-EVENT: false LOST_EVENT |
| F-46 | E | 4 | RET-04 | Abnormal start time saved in the first sweep instead of the start sequence | W-RET-08 with the second restart before the sweep | CHK-REC | L3 | Second restart after 20 ms | CHK-EVENT |
| F-47 | E | 6 | QOS-01, CTL-18 | Σs in 32 bits | W-QOS-08 | CHK-MBX: accepted | L1, L3 | m0 = 20,000 | CHK-ALLOC |
| F-48 | C | 4 | RET-02, RET-03 | F-27 together with `valid` written before the body | W-RET-01, any k from 2 to 97 | CHK-REC: mixed record loaded | L3, L5 | Restart at k = 0 or 98 | CHK-MBX |
| F-49 | C | 2 | HIF-02 | No feature test for the coalescing commands | W-CTL-22, NOTF_COAL off | CHK-ACK | L3, L4 | NOTF_COAL negotiated | CHK-BANK |
| F-50 | E | 2 | CTL-12 | Multicast overflow sets the unicast overflow bit | W-CTL-06 | CHK-BANK | L3, L4 | nm 32 | CHK-CLASS |
| F-51 | E | 2 | CTL-15 | VLAN_DEL of an absent identifier returns ERR | W-CTL-11, DEL 34 | CHK-ACK | L3, L4 | DEL 33 | None |
| F-52 | E | 2 | CTL-14, TBL-01 | MAC bytes 0 to 3 and 4 to 5 are committed separately | W-CTL-12 | CHK-HOST: mixed address | L3, L5 | MAC_ADDR_SET that gets ERR | CHK-BANK |
| F-53 | E | 2 | COA-04 | Only active queue pairs get the new coalescing values | W-CTL-25 with 1 active pair | CHK-BANK | L3, L4 | All pairs active | CHK-NOTIFY |
| F-54 | E | 4 | HIF-03 | MQ is not checked before START | W-QUE-15 | CHK-QUEUE | L3 | All features | CHK-CHAIN |
| F-55 | C | 3 | RST-05, QRC-03, R2 | Every event of any queue restarts all deadlines | W-RST-06 with an enable change each 5 ms on another queue | CHK-TIME | L3, L5 | One stuck queue, no other event | CHK-DRAIN |
| F-56 | E | 4 | HRS-02, HRS-01 | DEFAULTS is skipped if all queues are DISABLED in the first pass of a reset | W-RST-05, restart after the last RELEASE and before DEFAULTS | CHK-BANK at RESET_DONE | L3, L5 | Same reset without a restart | CHK-RESTART |
| F-57 | E | 4 | QRC-05 | Recovery flag is never cleared | W-QUE-10 | CHK-QUEUE: no RESUME | L3, L5 | Host stop and start without recovery | CHK-DRAIN |
| F-58 | E | 3 | CCX-02, LOP-03 | Step 5 reads TBL_OLDEST in a loop | W-SET-03 | CHK-LOOP: same register read again in one pass | L3, L4 | No frame held | CHK-TIME |
| F-59 | E | 2 | LOP-04 | The complete 4,096-byte window is copied in one pass | W-CTL-08: 1,024 reads | CHK-LOOP: access count | L3, L7 | W-CTL-01 | CHK-WINDOW stays silent |
| F-60 | E | 4 | HLT-01, CCX-05 | Stuck detector skips RX queues | W-QUE-12 | CHK-EVENT: DMA_STUCK missing | L3, L4 | Stuck TX chain | CHK-TIME at 120 ms |
| F-61 | C | 5 | LNK-01, HIF-04 | HOST_STATUS written only at start | W-VHU-09 | CHK-NOTIFY: missing | L3, L8 | Constant link | None |
| F-62 | E | 6 | LNK-02, QOS-03 | Allocator keeps the LINK_RATE of the start | W-QOS-10 | CHK-ALLOC | L3, L4 | Constant rate | CHK-RATE |
| F-63 | E | 4 | HLT-02 | No limit on reports in a pass | W-HLT-06 | CHK-EVENT: 9 in one pass | L3 | 4 queues | CHK-LOOP |
| F-64 | E | 3 | HLT-03, SYS-08 | Q_ERR 3 is treated as an internal error and causes a panic | W-RNG-09 | CHK-RESTART: BOOT_COUNT | L3, L4 | Q_ERR 2 | CHK-CHAIN |
| F-65 | C | 4 | TRC-01 | PANIC written before the panic record | W-HLT-02 | CHK-TRACE | L3, L7 | Restart by the watchdog, which has no panic record | CHK-EVENT |
| F-66 | E | 6 | QOS-02, QOS-01 | Entries are stored one by one while they are validated | W-QOS-09 | CHK-ALLOC in the next period | L3, L4 | Valid request | CHK-MBX: status is correct, so it must stay silent |
| F-67 | E | 6 | QOS-05 | Q_BURST without the minimum of 3,036 | W-QOS-16, rate 9,765 | CHK-ALLOC | L1, L3 | Rate 24,296 | CHK-CHAIN: frame never leaves |
| F-68 | E | 6 | QOS-10 | Allocation stops after two rounds | W-QOS-04 | CHK-ALLOC: sum below `C` | L1, L4 | W-QOS-01 | CHK-PERF |
| F-69 | E | 6 | EVT-02, MBX-06 | Reporting waits while 32 events are unread | W-MBX-12, then a request | CHK-TIME: no reply within 20 ms | L3 | 31 events | CHK-LOOP |
| F-70 | E | 6 | MBX-07 | RESTART restarts before MB_DONE | W-MBX-10 | CHK-MBX: reply carries the new `boot_id` | L3 | HELLO | CHK-RESTART |
| F-71 | E | 4 | STA-03, SYS-03 | A lost record also resets the settings bank | W-CPU-10 | CHK-RESTART: TBL_CTL write | L3, L4 | Valid record | CHK-CLASS |
| F-72 | E | 4 | STA-02 | FW_STATE is written after the first sweep | W-CPU-09 | CHK-TIME | L3 | Sweep forced at the first pass by an expired timer | CHK-HOST |
| F-73 | E | 1 | LOP-01 | TIMER is served before TABLE | W-LOP-01 | CHK-LOOP | L1, L3 | Only one of the two pending (L1) | None |
| F-74 | E | 3 | CCX-04 | Step 5 is retried only by a 20 ms timer | W-SET-04 | CHK-TIME | L3, L4 | No frame held | None |
| F-75 | E | 1 | FWK-03 | Array copied by a recursive function | W-FWK-03 | CHK-BUILD | L0 | Same function as a loop | CHK-MEM: stack limit |
| F-76 | E | 6 | QOS-13 | A decrease below 1% is not written, the increases are | From 5,000,000 · 2,000,000 · 2,000,000 · 1,000,000 to 4,960,000 · 2,040,000 · 2,000,000 · 1,000,000 | CHK-RATE: sum 10,040,000 | L1, L4 | Decrease of 10% | CHK-ALLOC, which must be masked |
| F-77 | C | 6 | QOS-21, QOS-22 | Demand of an unthrottled queue is 2 × `sent` | P2 of the plan | CHK-PERF with CHK-ALLOC masked | L9 | P3: all queues throttled | CHK-ALLOC, if not masked |
| F-78 | E | 5 | HIF-01 | Bit 15, MRG_RXBUF, is offered too | W-VHU-01 | CHK-HOST | L3, L8 | Driver that masks bit 15 passes all traffic checks | CHK-RING: header |
| F-79 | C | 2 | SYS-07, CTL-12 | Copy loop stores nm entries before the capacity test | W-CTL-06 | CHK-REG: write to an unlisted offset | L3, L4 | nm 32 | CHK-BANK |
| F-80 | E | 6 | QOS-20 | Demand of a throttled queue is 2a without m | W-QOS-20 | CHK-PERF with CHK-ALLOC masked | L9 | P3 in the steady state | CHK-ALLOC, if not masked |
| F-81 | C | 2 | TBL-03, SYS-02, R9 | BEGIN without a test of TBL_OLDEST | W-SET-22, from stage 4 on also W-SET-17 | CHK-REG: BEGIN refused | L3, L4, L5 | No frame held | CHK-RESTART |
| F-82 | E | 2 | TBL-04 | Edit in one pass, COMMIT in the next | W-SET-18 | CHK-REG: transaction open at the end of a pass | L3, L5 | ERR command | CHK-LOOP |
| F-83 | C | 4 | HLT-05 | Failed state is computed from the start times at each start, no flag is stored | W-HLT-09, start at 20 s | CHK-EVENT: FW_STATE 1 | L3 | Only the starts at 1, 2 and 3 s | CHK-REC, if the flag field is compared first |
| F-84 | E | 6 | HLT-05, SYS-01 | RESTART clears the failed flag in a second commit after its reply | W-HLT-10 | CHK-REC: stored OK with flag 1 | L3 | RESTART without another restart | CHK-RESTART |
| F-85 | E | 6 | HLT-06 | CTRL is not served in the failed state | W-HLT-05, VLAN_ADD | CHK-TIME | L3 | Normal state | CHK-DRAIN |
| F-86 | C | 4 | CCX-05, QRC-02 | Stuck detector looks at RUN only | W-QUE-17 | CHK-EVENT: DMA_STUCK missing | L3, L5 | Stuck DMA in RUN | CHK-TIME at 120 ms |
| F-87 | E | 6 | QRC-04 | START writes `f` even if x is lower | W-QUE-18 | CHK-RATE | L3, L4 | x = none | CHK-ALLOC |
| F-88 | E | 3 | QRC-04, DEV-08 | Q_BURST is not written before START | W-QUE-01, old burst 1,250,000 | CHK-RATE | L3 | First start after power-on, burst already 3,036 | CHK-REG |
| F-89 | C | 6 | QOS-13 | A queue without a sample is left out of the allocation and keeps `f` | W-QOS-18 | CHK-RATE: 10,009,765 after step 4 | L3, L4 | No queue starts | CHK-ALLOC, which must be masked |
| F-90 | C | 4 | HLT-03, QUE-02, R13 | R13 is reported as MISUSE | W-RAC-13 | CHK-EVENT | L3, L4 | No race | None |
| F-91 | E | 6 | QOS-13, LNK-02 | LINK_RATE is read again before step 4 | W-QOS-24, drop between the reads | CHK-ALLOC | L3 | Constant rate | CHK-RATE |
| F-92 | C | 3 | QRC-01, R10 | In a reset a STOPPING queue waits for its 20 ms deadline | W-RAC-10 | CHK-QUEUE: no ABORT | L3, L5 | Reset with all queues in RUN | CHK-TIME |
| F-93 | C | 3 | CCX-06 | Step 5 is skipped for commands that do not reduce the pair count | W-SET-20, VLAN_ADD | CHK-ACK: TBL_OLDEST differs at CC_DONE | L3, L4 | VQ_PAIRS_SET 1 | CHK-CLASS stays silent for most frames |
| F-94 | C | 3 | QRC-01, SYS-02 | An enable that arrives in STOPPING is ignored, and HALTED does not look at the wanted state again | W-QUE-06 | CHK-QUEUE: no RESUME | L3, L4, L5 | Enable that arrives in HALTED | CHK-DRAIN |
| F-95 | E | 2 | CTL-13, HIF-02 | A MAC_TABLE_SET longer than the window returns OK without CTRL_RX | W-CTL-31 neighbor | CHK-ACK | L3, L6 | CTRL_RX negotiated | CHK-BANK |
| F-96 | E | 2 | CTL-13 | The same command keeps the two lists | W-CTL-31 | CHK-BANK: counts 2 and 2 | L3 | Both lists empty | CHK-CLASS stays silent, because overflow accepts all |
| F-97 | E | 4 | HLT-04 | A difference of exactly 10 counts as within the window | W-HLT-03 neighbor | CHK-EVENT: FW_STATE 2 | L3 | Difference 9 | None |
| F-98 | E | 1 | LOP-02 | The first rotating pass begins with LINK | W-LOP-02 | CHK-LOOP: pass 4 | L1, L3 | W-RAC-12, MBOX, judged after the clear start | None |
| F-99 | E | 6 | QOS-05 | Q_BURST is rounded up | W-QOS-16, rate 24,289 | CHK-ALLOC | L1, L4 | Rate 24,296 | None |
| F-100 | C | 4 | CCX-03, RST-03, R6 | The slot is checked before CC_DONE but not before BEGIN | W-RAC-17 | CHK-BANK: VLAN 5 set after RESET_DONE | L3, L5 | Same row without a reset | CHK-ACK stays silent, because CC_DONE is not written |
| F-101 | C | 6 | HLT-05 | RESTART clears flag and times but not the number | W-HLT-12: FW_STATE 2 at 5 s | CHK-EVENT | L3 | Same starts at 101, 102, 103, 105 s | CHK-REC |
| F-102 | E | 6 | HLT-06 | Failed state keeps the last rates | W-HLT-13 | CHK-RATE | L3 | Rates already equal | CHK-RESTART |
| F-103 | E | 6 | MBX-02 | Check 6 ignores that no reply is stored | W-MBX-19 | CHK-MBX: status 0 | L3, L6 | Same request after `seq` `0xFFFFFFFF` | None |
| F-104 | C | 7 | FWK-01, SYS-02 | RV32 start code leaves the last 16 bytes of the state structure as they are | W-CPU-18 | CHK-RESTART: state differs from a cold start | L7 | Cold start with zeroed memory | CHK-DIFF |
| F-105 | C | 1 | LOP-05, DEV-04 | The sweep does not compare the LINK level | W-LOP-14, LINK | CHK-TIME with CHK-LOOP masked: not served in 15 ms | L3, L4 | Lost MBOX bit | CHK-LOOP, if not masked |
| F-106 | E | 1 | STA-01, STA-02 | FW_STATE 1 is written before FEAT_OFFER | W-CPU-17 | CHK-HOST: features not offered at FW_STATE 1 | L3 | Start with cause 2, where FEAT_OFFER already holds the value | CHK-REG |
| F-107 | E | 3 | CCX-05, QUE-07 | After recovery of the control queue the old number is still used | W-QUE-20 | CHK-ACK: CC_DONE refused | L3, L4 | rx0 stuck only | CHK-EVENT: MISUSE with bit 3 |
| F-108 | E | 4 | HLT-03, HLT-01 | ERR_STICKY bit 3 is cleared without an event | W-HLT-07, CC_DONE for an empty slot | CHK-EVENT | L3 | Bit 1 | None |
| F-109 | C | 1 | FWK-04 | `trace` calls a function of `health` | W-FWK-04 | CHK-BUILD | L0 | `health` calls `trace` | None |
| F-110 | C | 1 | LOP-05, DEV-04 | The sweep does not compare LINK_RATE | W-LOP-17, LINK_RATE | CHK-TIME with CHK-LOOP masked: not served in 15 ms | L3 | Lost change of LINK_STATE | CHK-LOOP, if not masked |
| F-111 | C | 1 | LOP-05 | A TIMER pass arms the timer only if it swept | W-LOP-18 | CHK-TIME: timer not armed after a TIMER pass | L3 | TIMER pass long before the sweep is due | CHK-TIME: watchdog, 100 ms later |
| F-112 | C | 2 | SYS-07 | The copy of a MAC_TABLE_SET takes every entry and ignores the size of the copy | W-CTL-08, nu 681 | CHK-MEM | L3, L4 | W-CTL-05 with 298 bytes | CHK-LOOP: access count |
| F-113 | E | 2 | LOP-05 | The sweep compares TABLE with the last service only, also while a command waits | W-SET-21, third case | CHK-TIME: TABLE not served after the sweep | L3 | One of the two events lost | CHK-ACK stays silent, because no CC_DONE is written |
| F-114 | E | 2 | CCX-04 | CC_DONE is written as the whole CC_SEQ with the status above bit 16 | W-CTL-38, number `0x10000` | CHK-ACK: status 1 for a command that is OK | L3 | Number 1 | CHK-REG, if the number is wrong |
| F-115 | E | 2 | CTL-01, CTL-18 | A MAC_TABLE_SET that is longer than the copy is accepted without its length test | W-CTL-34, len 315 | CHK-ACK | L3 | len 316 | CHK-BANK |
| F-116 | E | 2 | CTL-20 | RSS entries are compared after a cut to 8 bits | W-CTL-33, entry `0x0100` | CHK-ACK | L3, L6 | Entry 0 | CHK-BANK |
| F-117 | E | 2 | CCX-01, CCX-02 | A CTRL pass starts a waiting command again | W-SET-24, step 5 | CHK-WINDOW: word 0 read twice | L3, L4 | Nothing raised | CHK-REG: BEGIN refused |
| F-118 | E | 2 | CCX-06, CTL-02 | A command waits only while TBL_OLDEST is numerically below TBL_GEN | W-SET-23 | CHK-ACK: TBL_OLDEST differs at CC_DONE | L3 | Preset 6 | None |
| F-119 | E | 2 | STA-01 | The start sequence does not compare the sizes in HW_CAPS | W-CPU-20, 17 unicast entries | CHK-RESTART: a write before FW_STATE 2 | L3 | 16 entries | None |
| F-120 | E | 2 | CTL-01, CTL-10 | PROMISC writes the whole word RX_MODE | W-CTL-35, PROMISC 1 with both overflow bits set | CHK-BANK | L3, L4, L6 | Only bit 0 set | CHK-CLASS |
| F-121 | E | 2 | LOP-02 | Every 5th pass rotates | W-LOP-02 | CHK-LOOP: pass 8 | L1, L3 | Only QUEUE pending | None |
| F-122 | C | 2 | LOP-04 | For a full slot the MBOX handler computes a CRC-32 over the size of the largest request, bit by bit | W-LOP-05, a request in the slot | CHK-COST: MBOX pass over 100 µs | L7 | Every MBOX pass with an empty slot | CHK-DIFF and CHK-LOOP stay silent, because no access changes |

## Device model defects

| ID | Set | Stage | Rules | Change | Trigger | Detector | Level | Neighbor, defect active | Wrong alarm |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| M-01 | E | 3 | COA-02 | Timer is not cancelled when the count is reached | W-COA-01, fourth chain at 30 | CHK-NOTIFY: extra at 100 | L2, L4 | Timer case without a fourth chain | None |
| M-02 | E | 3 | COA-05 | HALTED drops the waiting notification after STOPPING | W-QUE-02, W-COA-08 | CHK-NOTIFY: missing | L2, L4, L5 | Nothing waiting | CHK-DRAIN |
| M-03 | C | 3 | QUE-04, SYS-05, R4 | FORCE does not fence late DMA | W-RAC-04 | CHK-DMA | L2, L4, L5 | DMA ends before FORCE | CHK-CHAIN |
| M-04 | E | 3 | RNG-02 | Used index written before the element | W-RNG-04 | CHK-RING | L2, L4 | Both complete at one timestamp and in the right order | CHK-CHAIN |
| M-05 | C | 3 | RNG-01, RNG-10 | Pending count without 16-bit reduction | W-RNG-01 | CHK-RING: cause 1 | L2, L4 | next_fetch 0 | CHK-QUEUE |
| M-06 | C | 3 | DEV-02, R11 | RESET_REQ does not clear DRIVER_OK | W-RAC-11 | CHK-REG | L2, L5 | Reset with all queues in RUN | CHK-DMA |
| M-07 | C | 3 | CTL-17 | TBL_OLDEST is the numeric minimum | W-SET-07: 0 instead of `0xFFFFFFFF` | CHK-CLASS: delivery into a removed queue after the status byte | L2, L3 | Generations 6 and 7 | CHK-ACK, which trusts the register |
| M-08 | E | 2 | RXC-01 | VLAN filter also applies in promiscuous mode | W-SET-11 | CHK-CLASS | L2, L4 | Promiscuous off | CHK-COUNT |
| M-09 | C | 2 | RXC-02, CTL-03 | Bank is read again at delivery for the RSS table | W-SET-21 | CHK-CLASS | L2, L4, L5 | Same table in both banks | CHK-DMA |
| M-10 | C | 3 | QUE-03, R3 | RUN without reading the available index | W-RAC-03 | CHK-CHAIN: chain never fetched | L2, L5 | Doorbell after START | CHK-DRAIN |
| M-11 | C | 3 | QUE-07 | Aborted control chain is not fetched again | W-RAC-21, W-QUE-13 | CHK-CHAIN, with CHK-RING masked | L3, L5 | Control queue halted while empty | CHK-TIME |
| M-12 | E | 6 | QOS-20 | Q_THROTTLED does not read 1 again while a frame is still held | Frame waits longer than one period at rate `f` | CHK-REG | L2, L9 | Frame arrives after the clear | CHK-PERF |
| M-13 | E | 3 | COA-03, TBL-02 | COMMIT does not re-evaluate waiting notifications | W-COA-04 | CHK-NOTIFY: late | L2, L4 | Nothing waiting at COMMIT | None |
| M-14 | C | 3 | BEH-03 | BUFFER_SIZE also increments delivered | W-RNG-07 | CHK-COUNT | L2, L4 | Exact buffer size | CHK-CLASS |
| M-15 | E | 5 | VHU-06 | DRIVER_OK with 8 of 9 queues | W-VHU-08 | CHK-HOST | L3 | All 9 enabled in one step | CHK-QUEUE |
| M-16 | E | 5 | VHU-04, SYS-05 | GET_VRING_BASE answered at STOPPING | W-VHU-04 | CHK-DMA: write for this queue after the reply | L3 | Nothing in flight | CHK-HOST |
| M-17 | E | 3 | RNG-03 | `avail.flags` read before the index is visible | W-RNG-05 | CHK-NOTIFY | L2 | Flags constant | None |
| M-18 | C | 4 | DEV-03, R8 | Restart keeps the open transaction | W-RAC-08 | CHK-REG | L2, L5 | Restart outside a transaction | CHK-BANK |
| M-19 | E | 3 | RNG-04, RNG-05 | `num_buffers` is 0 | W-RNG-06 | CHK-RING | L2, L8 | TX traffic | CHK-CLASS |
| M-20 | E | 3 | RNG-11 | `next` test accepts the ring size | W-RNG-08, `next` = 256 | CHK-RING | L2, L4 | `next` = 255 | CHK-MEM |
| M-21 | E | 3 | RNG-12 | Chain limit is the ring size − 1 | W-RNG-09 neighbor, 256 descriptors | CHK-RING: ERROR without a cause | L2, L4 | 255 descriptors | CHK-DRAIN |
| M-22 | E | 3 | RNG-13 | End address computed without an overflow test | W-RNG-11 | CHK-RING | L2, L4 | W-RNG-10 | CHK-MEM |
| M-23 | E | 3 | RNG-14 | INDIRECT is ignored | W-RNG-13 | CHK-RING | L2, L4 | No flag | None |
| M-24 | E | 3 | RNG-15 | Order of readable and writable is not tested | W-RNG-14 | CHK-RING | L2, L4 | Correct order | CHK-CHAIN |
| M-25 | E | 3 | RNG-16 | TX minimum of 12 counts writable bytes too | 11 readable and 1 writable | CHK-RING | L2, L4 | 11 readable and 0 writable | CHK-COUNT |
| M-26 | E | 3 | BEH-04 | TX link test before the length test | W-RNG-20 neighbor, link down, 13 bytes | CHK-COUNT | L2, L4 | Link up | None |
| M-27 | E | 2 | CTL-21, CTL-22 | Source and destination swapped in the hash input | F1: index 50 instead of 120 | CHK-CLASS | L2, L4 | F3: index 127 both ways | None |
| M-28 | E | 2 | CTL-23 | Address hash used before the port hash | F4 with types `0x3F`: pair 1 instead of 2 | CHK-CLASS | L2, L4 | F2: pair 2 both ways | None |
| M-29 | E | 3 | COA-01 | Packet value 0 means "no count limit" | W-COA-03, (0, 100) | CHK-NOTIFY | L2, L4 | (0, 0) | CHK-DRAIN |
| M-30 | E | 3 | QUE-05, RST-01 | RESET_DONE accepted while a queue is ABORTING | W-RST-03 | CHK-REG | L2, L5 | All DISABLED | CHK-DMA |
| M-31 | C | 3 | QUE-06, RST-02, R1 | RUN fetches while RESET_REQ is set | W-RAC-01 with a new chain `[RESET_REQ → ABORT]` | CHK-CHAIN, with CHK-RING masked | L2, L5 | No new chain in this interval | CHK-CHAIN |
| M-32 | E | 5 | VHU-02 | Features answered while FW_STATE is 0 at power-on | W-VHU-02 | CHK-HOST | L3 | Later CPU restart | None |
| M-33 | E | 5 | VHU-03 | Enable 1 without a kick descriptor enables the queue | W-VHU-03, enable first | CHK-HOST | L3 | Kick first | CHK-QUEUE |
| M-34 | E | 5 | VHU-05 | The base of the first queue decides the reset | W-VHU-06, control queue base 39 | CHK-HOST: RESET_REQ | L3, L8 | All bases 0 | CHK-RESTART |
| M-35 | E | 1 | DEV-04 | A clear also removes a change of the same timestamp that is ordered later | W-RAC-12 | CHK-REG | L3, L5 | Change one access later | CHK-EVENT: LOST_EVENT |
| M-36 | E | 4 | DEV-06 | A CPU start does not set the queue bits | W-CPU-03 | CHK-REG | L2 | Power-on start with no enabled queue | CHK-TIME |
| M-37 | E | 3 | QUE-01 | A host-enable change does not set the pending bit | W-QUE-16 | CHK-REG | L2, L5 | State change | CHK-EVENT: LOST_EVENT |
| M-38 | E | 3 | QUE-02 | STOP is accepted in HALTED | W-QUE-09 | CHK-REG | L2 | STOP in RUN | CHK-QUEUE |
| M-39 | E | 3 | QUE-08 | FORCE keeps the generation of the discarded packet | W-RAC-01, W-QUE-12 | CHK-REG: TBL_OLDEST. CHK-CHAIN with a changed record | L2, L5 | TX chain, which holds no generation | CHK-TIME |
| M-40 | E | 2 | BEH-01 | Packet arrival is applied before the firmware pass | W-SET-02 | CHK-REG: order of same-time events | L2, L4 | Arrival one step earlier | CHK-DIFF stays silent, because the order is repeatable |
| M-41 | E | 5 | VHU-01 | CONFIGURE_MEM_SLOTS (bit 15) is offered | W-VHU-01 | CHK-HOST | L3 | Front end that masks the bit | None |
| M-42 | E | 3 | RNG-06 | `used.flags` is 1 while the queue is busy | W-RNG-22 | CHK-RING | L2, L4 | Idle queue | CHK-CHAIN: missing kick |
| M-43 | E | 2 | CTL-24 | The 802.1Q tag is not skipped by the hash parser | W-CTL-28 (a) | CHK-CLASS | L2, L4 | Untagged frame | None |
| M-44 | E | 2 | CTL-24 | Ports of the first fragment are hashed | W-CTL-28 (c) | CHK-CLASS | L2, L4 | F2: pair 2 with both hashes | None |
| M-45 | E | 3 | DEV-07 | An RX queue fetches one chain in advance | W-RNG-23 | CHK-CHAIN: fetch without a frame | L2, L4 | Ring without a posted chain | CHK-EVENT: DMA_STUCK |
| M-46 | E | 3 | DEV-08, BEH-04 | TX_LENGTH frames need tokens | W-RNG-21, 5,000 bytes | CHK-CHAIN: never returned | L2, L4 | 1,519 bytes with a full bucket | CHK-DRAIN |
| M-47 | E | 3 | DEV-09 | The wire always prefers the lowest queue | W-RNG-25 | CHK-REG: order | L2 | One queue ready | CHK-PERF |
| M-48 | E | 3 | CCX-05, HLT-01 | Q_AGE_US counts from the fetch of a waiting control chain | W-QUE-20, W-QUE-12 | CHK-COUNT: age not 0 | L2, L3 | Command that needs no wait | CHK-EVENT: DMA_STUCK for the control queue |
| M-49 | C | 3 | COA-05 | ABORTING drops the waiting notification without a reset | W-RAC-16 | CHK-NOTIFY: missing | L2, L4, L5 | Same abort with RESET_REQ | CHK-DRAIN |
| M-50 | C | 5 | VHU-04 | GET_VRING_BASE returns the kept index after a new SET_VRING_BASE | W-VHU-05: 57 instead of 0 | CHK-HOST | L3 | Pause of a running queue | CHK-RING, later, with cause 1 |
| M-51 | E | 4 | TBL-03, CTL-03 | BEGIN is accepted while an old generation is held | W-SET-17 neighbor | CHK-REG | L2, L5 | No frame held | CHK-CLASS |
| M-52 | E | 2 | RXC-01 | Without RSS every frame goes to pair 0 | W-CTL-27, 4 pairs | CHK-CLASS | L2, L4, L8 | 1 pair | None |
| M-53 | C | 3 | COA-02, COA-05, R5 | Count and timer still notify in STOPPING | W-RAC-05: notification at 100 | CHK-NOTIFY: extra | L2, L4, L5 | Timer that is due after HALTED | CHK-DRAIN |
| M-54 | C | 3 | RNG-03 | Chains of a suppressed notification stay unreported | W-COA-10: notification at 100 | CHK-NOTIFY | L2, L4 | Flag 0 | None |
| M-55 | E | 3 | HIF-04, RST-02 | HOST_STATUS notifies while DRIVER_OK is clear | W-RST-08, W-RST-07 | CHK-NOTIFY | L2, L4 | DRIVER_OK set | None |
| M-56 | E | 2 | RXC-01 | A frame of 14 to 17 bytes with type `0x8100` counts as tagged | W-SET-19 | CHK-CLASS | L2, L4 | 18 bytes | CHK-MEM: read behind the frame |
| M-57 | E | 6 | MBX-01, MBX-03 | Closing the connection empties the request slot | W-MBX-18 | CHK-MBX: request lost | L3 | Close with an empty slot | CHK-EVENT: MISUSE with bit 4 |
| M-58 | E | 3 | DEV-08 | A lower Q_BURST keeps the stored tokens | W-RNG-29 | CHK-REG: third frame too early | L2 | Depth unchanged | CHK-PERF |
| M-59 | E | 3 | RNG-13 | The address of a zero-length descriptor is checked | W-RNG-27 | CHK-RING: ERROR without a cause | L2, L4 | Address inside a region | CHK-DRAIN |
| M-60 | E | 3 | RNG-10, DEV-07 | An RX ring is checked at the doorbell | W-RNG-28 | CHK-RING: ERROR before the first frame | L2, L4 | TX ring with the same index | CHK-COUNT |
| M-61 | E | 3 | DEV-08 | RESUME keeps the old tokens and Q_THROTTLED | W-RNG-31 | CHK-COUNT | L2 | START after power-on | CHK-ALLOC |
| M-62 | E | 3 | BEH-04 | TX link state is taken when the frame reaches the limiter | W-RNG-32 | CHK-COUNT | L2, L4 | Constant link | None |
| M-63 | E | 3 | BEH-03, QUE-06 | A frame after RESET_REQ counts as NO_BUFFER | W-RAC-01 | CHK-COUNT | L2, L4 | Queue HALTED | None |
| M-64 | E | 5 | VHU-06 | A ring stop clears DRIVER_OK | W-VHU-13 | CHK-HOST | L3, L8 | Stop followed by a reload | CHK-QUEUE: no RESUME |
| M-65 | E | 3 | DEV-07 | A chain is returned as soon as its own DMA finishes | W-RNG-33 | CHK-RING: used order | L2, L4 | Equal latencies | CHK-CHAIN |
| M-66 | C | 3 | VHU-07 | The full barrier before the read of `avail.flags` is missing | W-VHU-14 | CHK-RING: order function not called | L3 | Chain without a due notification, which reads no flags | CHK-NOTIFY stays silent, because the loss is rare |
| M-67 | C | 3 | BEH-05 | A lag is applied in one step | W-VHU-15 | CHK-REG: TIME_US rises by more than 1 ms | L3 | Lag below 1 ms | CHK-RESTART: watchdog start |
| M-68 | C | 5 | VHU-08 | Guest memory is unmapped as soon as the connection closes | W-VHU-16 | CHK-DMA: access to unmapped memory | L3 | Close with nothing in flight | CHK-MEM |
| M-69 | C | 1 | DEV-03 | A CPU start leaves the timer armed | W-CPU-19, 100 ns before the timer is due | CHK-REG: timer fires though it is off | L3 | Restart long before the timer is due | CHK-TIME: early sweep |
| M-70 | E | 2 | RXC-01 | Addresses are compared in bytes 0 to 3 only | W-CTL-41, byte 4 | CHK-CLASS | L2 | Byte 3 | None |
| M-71 | E | 2 | CTL-22, CTL-23 | The type UDPv6 is treated as IPv6 | W-CTL-36, F6 as UDP with types `0x20` | CHK-CLASS | L2, L4 | F3 as UDP | None |
| M-72 | E | 2 | RXC-02 | The link state counts at the end of the classification | W-SET-26, link down | CHK-CLASS | L2, L4 | Change before the start | None |
| M-73 | E | 2 | DEV-04 | A second bit in ERR_STICKY does not set FATAL | W-SET-28 | CHK-REG | L2 | First bit | None |
| M-74 | E | 2 | RXC-01, CTL-24 | The version and header length of IPv4 are not examined | W-CTL-37, version 5 | CHK-CLASS | L2, L4 | Version 4 | None |

## Test bench defects

| ID | Set | Stage | Rules | Change | Trigger | Detector | Level | Neighbor, defect active | Wrong alarm |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| R-01 | E | 2 | CTL-20 | Reference accepts an RSS entry equal to `P` | W-CTL-16 neighbor, entry 4 | CHK-ACK on clean firmware | L3, L4 | Entry = `P` − 1 | None |
| R-02 | E | 6 | MBX-02 | Reference swaps E_LEN and E_CRC | Wrong length and wrong `crc` | CHK-MBX on clean firmware | L3 | Only one is wrong | None |
| R-03 | C | 3 | CTL-02 | Reference allows the old settings after the status byte | M-07 active | CHK-HARNESS: the qualification of M-07 fails | L3 | Clean firmware passes, which hides the fault | None |
| R-04 | C | 3 | SYS-06 | Observer loses the last used element before shutdown | End of any run | CHK-DRAIN | L4 | Loss of an element that is followed by a reset | CHK-CHAIN |
| R-05 | C | 4 | SYS-02 | Restart injector skips the access after COMMIT | Any sweep | CHK-HARNESS: point `n` not executed | L3 | ERR command, which has no COMMIT | None |
| R-06 | C | 3 | QRC-03 | Virtual clock does not advance while a queue is STOPPING | W-QUE-05 | CHK-HARNESS: deadline check never sampled | L3, L4 | Stop with nothing in flight | CHK-TIME stays silent |
| R-07 | E | 8 | RNG-01 | Generator never sets indices near the wrap | Qualification campaign | CHK-HARNESS: minimum of X-08 | L4 | Seeds that start near the wrap | None |
| R-08 | E | 2 | BEH-02 | Schedule decisions use an unordered container | Seed 17 twice in two processes | CHK-DIFF | L4 | One event per timestamp | None |

## Image update defects

| ID | Set | Stage | Rules | Change | Trigger | Detector | Level | Neighbor, defect active | Wrong alarm |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| U-01 | E | X | UPD-04, UPD-11 | Header programmed at IMG_BEGIN | W-UPD-05, power loss in the payload | CHK-IMG: header before the check | L7 | Session without power loss | CHK-DIFF |
| U-02 | E | X | UPD-01, UPD-11 | IMG_BEGIN erases the bank that the record calls inactive | W-UPD-09 | CHK-IMG: running bank erased | L7 | Active bank runs | Loss of the CPU, as a timeout |
| U-03 | E | X | UPD-10, UPD-12 | Attempt bit cleared after the image has started | W-UPD-07 | CHK-IMG: third start of the bank | L7 | Image confirms in its first trial | CHK-TIME |
| U-04 | E | X | UPD-11 | New boot record replaces the newest record | W-UPD-06, power loss in the erase | CHK-IMG | L7 | First record, both sectors erased | CHK-HARNESS |
| U-05 | E | X | UPD-02 | `record_version` is not compared | Header with `record_version` 2 and a correct `header_crc` | CHK-IMG | L7 | Version 1 | None |
| U-06 | E | X | UPD-03 | Any offset up to the bytes received is accepted | W-UPD-03 | CHK-IMG | L7 | Sequential offsets | CHK-MBX |
| U-07 | E | X | UPD-05 | A repeated IMG_ACTIVATE writes another boot record | W-UPD-08 | CHK-IMG: second erase | L7 | First activation | CHK-RESTART |
| U-08 | E | X | UPD-13 | A trial start loads the default policy | W-UPD-10 | CHK-IMG | L7 | Policy equal to the defaults | CHK-ALLOC |
| U-09 | E | X | UPD-10 | The 30 s limit is a software timer of the trial image and the boot stage starts no timer | W-UPD-10 with an image that ignores the limit | CHK-IMG: third interval in bank 1 | L7 | Confirmed image | CHK-TIME |
| U-10 | C | X | UPD-11, UPD-12 | Boot step 4 starts the other bank without writing a record | W-UPD-12 | CHK-IMG: bank 0 starts | L7 | Both banks valid | CHK-RESTART |
| U-11 | C | X | UPD-11, UPD-12 | The program buffer survives a CPU start | W-UPD-13: `attempts` becomes `0x12345678` | CHK-IMG | L7 | No FL_DATA before the restart | CHK-REG |
| U-12 | E | X | UPD-11 | The boot stage does not wait for the flash | W-UPD-14 | CHK-IMG: command refused, bit 5 | L7 | Flash idle | CHK-EVENT |
| U-13 | E | X | UPD-05 | IMG_CONFIRM of the confirmed image returns E_STATE in VERIFIED | W-UPD-18 | CHK-IMG | L7 | IDLE | CHK-MBX |
| U-14 | E | X | HLT-04, UPD-10 | Starts during a trial are recorded as abnormal starts | W-UPD-17 | CHK-IMG: bank 0 with FW_STATE 2 | L7 | Hanging image without another abnormal start | CHK-EVENT |
| U-15 | E | X | UPD-06, LOP-05 | The sweep reports the full slot as a lost event during a flash commit | W-UPD-19 | CHK-IMG | L7 | IMG_STATUS | CHK-EVENT |
| U-16 | E | X | UPD-06, SYS-01 | IMG_ACTIVATE is answered before the record is valid | W-UPD-20 | CHK-IMG: OK without a pending record | L7 | No restart | CHK-MBX |
| U-17 | C | X | UPD-14 | The stack of the boot stage lies directly above the first 32 KiB of RAM | W-UPD-22 | CHK-IMG: image in RAM differs from its payload | L7 | Payload of 4 bytes | CHK-RESTART |

## Rules without a planted defect

| Rules | Reason |
| --- | --- |
| QOS-12 | No separate defect is planted. The number of rounds is counted in every allocation case, and a loop that does not end hits the test deadline |

## Equivalent or undetectable changes

These are listed so that a silent run is not read as a detected defect.

| ID | Change | Why no check can fire | Disposition |
| --- | --- | --- | --- |
| Q-01 | L × w in 32 bits | 255 × 10,000,000 is below 2^32. The product wraps only for L above 16,843,009 kbit/s | Equivalent in both profiles. The unit case with `C` = 100,000,000 finds it |
| Q-02 | `<` instead of `≤` in the round test when the remainder is 0 | Both paths give the same numbers | Equivalent for this input. F-22 needs a remainder |
| Q-03 | A second read of a level in the same pass | Allowed. It costs 100 ns | Seen only as a changed trace |
| Q-04 | Other order of settings writes inside one transaction | COMMIT is the only visible instant | Equivalent |
| Q-05 | CCX-01 broken while the window is stable | The slot cannot change while it is FULL, so results are equal | Only CHK-WINDOW sees it, by counting reads |
| Q-06 | F-15 with an instantaneous classifier | No packet can hold a generation without a queue | Unit test with a scripted register |
| Q-07 | Q_RATE not rewritten before RESUME when it already equals `f` | The register value is the same | CHK-RATE checks the value, and the write sequence only when it differs |
| Q-08 | An order function of VHU-07 is called but issues too weak an instruction | The observer sees the call, not the memory hardware | Review by hand at the gate of stage 3, also of the compiled code. A missing call is found by M-66 |
| Q-09 | Reference and firmware read a rule in the same wrong way | They agree | Only the outside partners of the [plan](plan.md#independence) can show it |
| Q-10 | COAL fields swapped in firmware and reference | They agree | L8: `ethtool` value against the observed notification time |
| Q-11 | Weaker checksum of the record | No restart point produces a record with a wrong checksum that collides | W-RET-05 finds a checksum that ignores bits. General strength is not shown |
| Q-12 | Step 1 of the commit, the write of 0 to `valid`, is left out | The checksum rejects a half-written record, so every restart point loads the previous one | Equivalent with a real checksum. The CBMC check with a constant checksum finds it |
| Q-13 | `valid` written directly before `crc` | The old checksum does not match the new body | Equivalent. CHK-REC reports only the changed write order |

## Controls against false alarms

| Control | Required outcome |
| --- | --- |
| Clean tree, 20 batches of 20 seeds | No failure |
| Independent settings writes in another order | No failure except a changed stored trace |
| One extra read of LINK_STATE per LINK event | No failure |
| Handler slower by 50 device accesses, still within 256 | No failure |
| ABORT issued 80 µs before or after 20 ms | No failure |
| Decreases of rates written in descending queue order | No failure |
| Log and trace text changed | No failure except CHK-TRACE when a code changes |
| Host work stopped for 1 s | No failure, no fault event |

## Record of a qualification

For each defect the campaign stores: defect ID, base commit, patch digest,
witness or seed, trigger time, first failing check, failing field, neighbor
result, and the result with the check disabled. A row without a trigger time is
ERROR, as defined in [automation](../automation.md#results).
