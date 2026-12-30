# Stage 3: firmware

Add the queues, their recovery and the host reset to the merged firmware. Read the [common
rules](README.md) first. The frozen expectations of a part and the device model of the same
part are merged before you hand over yours.

## Scope

- [What exists in stage 3](../plan.md#what-exists-in-stage-3), one pull request for each part. Nothing of a later part or stage, also not as an empty function.
- Part 1: QRC-01 for DISABLED, QRC-04, HIF-03 without its event, HRS-01 and HRS-02 for queues that are DISABLED, trace records 3 and 6.
- Part 2: QRC-01 to 06, HRS-01, HRS-02, RST-03 to 05, CCX-03 and CCX-05 for a slot that is emptied, recovery from stuck DMA without its event.
- Part 3: `firmware_varying_words` of `interface/firmware_port.h`.
- [Reconciler](../spec/firmware.md#queue-reconciler), [host reset](../spec/firmware.md#host-reset), [queue commands](../spec/device-interface.md#queue-states), [races](../spec/device-interface.md#races).

## Deliver

1. The part, with the CMake target property `NIC_PART` of `firmware` set to its number. With part 3 it is `NIC_STAGE` 3 instead.
2. The new numbers in `firmware/rv32/baseline.toml` and `docs/timing.md` in the same pull request, with the reason.
3. In part 3 the list of words with one line for each, which says why the value has no influence beyond its kind.

## Exact behavior

| Case | Result |
| --- | --- |
| DRIVER_OK rises with all nine queues enabled, all DISABLED | One HOST pass writes nine START. Before each TX START come Q_RATE = floor(C / 1,024) and Q_BURST = 3,036: 9,765 at 10,000,000 kbit/s, 976 at 1,000,000 |
| RESET_REQ while every queue is DISABLED and no old generation is held | The HOST pass writes BEGIN, DEFAULTS, COMMIT and RESET_DONE, in this order, and no queue command |
| DRIVER_OK set without MQ in FEAT_DRIVER | No queue command |
| STOPPING read first at 5,000 µs, still STOPPING | ABORT in the first pass that calls the reconciler with a pass time of 25,000 or later |
| The host switches the queue off and on during STOPPING | No command, and the deadline stays |
| ABORTING read first at 30,000 | FORCE from 50,000 on. The same pass reads Q_STATE again and acts on HALTED |
| RESET_REQ with one queue in each state | RUN, STOPPING, ERROR: ABORT. HALTED: RELEASE. ABORTING: nothing before its own deadline. DISABLED: nothing |
| A sweep reads Q_AGE_US = 20,001 in RUN | STOP in the same pass. With 20,000 nothing |
| The queue under recovery becomes HALTED, the host still wants it | RESUME. For a TX queue after Q_RATE and Q_BURST |
| A command waits for an old generation when its slot is emptied | The next TABLE pass drops it. No BEGIN, COMMIT or CC_DONE for it |
| START is refused, because RESET_REQ came after the read of HOST_STATE | Bit 0 of ERR_STICKY. The FATAL pass clears it and requests an early sweep. The HOST pass goes on with the reset |

## Points that follow from the rules

- Call the reconciler per queue and per pass once, and once more only after FORCE.
- The state that the reconciler reads in a HOST or TIMER pass is not the *last service* of the sweep. The pending bit of the queue is set anyway, so a QUEUE pass follows.
- A deadline needs a start time and the state it belongs to. RUN after STOPPING, or a CPU start, ends it.
- Compare times as DEV-01 does. TIME_US wraps every 71.6 minutes.
- The TIMER pass arms the earliest due time. No other pass writes TIMER_CMP.
- The reset step reads Q_STATE itself, after the last queue command of the pass.
- *Defaults committed* is a fact about the present request. It ends with RESET_DONE and with a CPU start. Committing them twice changes nothing.
- QUE-07 lets every queue fetch its discarded chains again after RESUME. The firmware does nothing for it. The control queue gets the same command with a new CC_SEQ. The rules of stage 2 already treat it as a new one.
- The control queue is served like any other. Its age is 0 while a command waits in the slot.

## Computing time

Every pass stays within LOP-04 without a split. A [table](../spec/firmware.md#deadlines-in-numbers)
gives the largest number of accesses, as a claim to check. The longest is a TIMER pass with
164: sweep, nine FORCE, nine RELEASE and the reset step. It leaves 10,000 − 1,640 = 8,360
instructions. The TIMER pass of part 1 takes 790, so about 420 are left for each of 18 calls
with its trace record, and for the reset step. If a pass does not fit, stop and report: a
split would break QRC-03.

Free choices: the order of reads within a call, whether queues are served in ascending
order, where a pass reads FEAT_DRIVER and LINK_RATE, the order of the trace record and its
command, and everything inside a module.

## Stop and ask

If two sentences of the specification lead to different commands, or if a pass does not fit
100 µs or 256 accesses.

## Checked by

`gcc`, `clang`, `sanitize`, `static` and `rv32`. Tests of your own go to `firmware/tests`,
with the scripted device extended by the queue commands. Do not run `directed`,
`stage 3` or the guest: qualification does, and reports a failure as rule, stimulus,
expected and actual result.
