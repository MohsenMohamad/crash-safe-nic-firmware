# Stage 1: verification

Freeze what stage 1 must do before any firmware or device model exists. Read the
[common rules](README.md) first. Extended rows run too, but only core rows close
the gate.

## Scope

| Kind | Rows |
| --- | --- |
| Core witnesses | W-LOP-01, 02, 03, 07, 08, 14, 17, 18, W-RAC-12, W-CPU-17, 19, W-FWK-01, 03, 04 |
| Extended witnesses | W-LOP-09, 11, 16, W-CPU-08, W-FWK-02 |
| Core defects | F-11, F-37, F-44, F-105, F-109, F-110, F-111, M-69 |
| Extended defects | F-36, F-45, F-73, F-75, F-98, F-106, M-35 |
| Gate | [Both sentences of stage 1](../plan.md#stage-1-loop), with the saturating load |

## Deliver, in this order

1. A freeze commit: for each row the literal stimulus, expected entries, allowed freedom and neighbor. Later changes name their cause.
2. The checks CHK-LOOP, CHK-TIME, CHK-REG, CHK-TRACE, CHK-HOST, CHK-RESTART and CHK-HARNESS as readers of `Observation`, each with hand-written records that pass and that fail. These self-tests run in `gcc`, `clang` and `sanitize` at once.
3. The rows in `tests/directed`: L1 on `interface/firmware_units.h`, L2 on `make_device`, L3 on `make_machine`. Each test has its row ID in its name.
4. The preset `candidate`, the command `directed` and `ci/run.sh stage 1`, as [automation](../automation.md#results) defines them. A self-test shows `NOT_RUN` and exit 2 for every row while nothing is bound, and that `gcc` lists none of these rows.
5. The job `static` in `tools/nict/structure.py`: rows W-FWK-01 to 04, cppcheck and `-fanalyzer`, with clean and faulty samples. It joins `ci/jobs.txt` with the firmware, because before that it checks nothing (AUT-03).
6. The job `trace`, which joins `ci/jobs.txt` now. It holds the number of the last closed stage, which is 0.
7. A runner that applies a defect patch to a temporary copy, and reports trigger, first failing check and neighbor. It is tried on a sample of its own.
8. The list of adopted MISRA and CERT rules with the tool of each, in `docs/standards.md`. The firmware author needs it before the first line.
9. A check in `lint` that `interface/registers.h` equals the tables of the device interface, and a capability test for `-fcallgraph-info=su` and for `wfi` in Unicorn.

## Rules

- A record with a gap or without `closed` is ERROR. Count accesses in the `Scheduler` as well and compare.
- Derive the software-pending bits from the start sequence, the sweep table and ERR_STICKY. Never ask the firmware.
- Checks must accept every freedom: position of the TIME_US read, order of reads in a sweep, extra reads, a rewritten HOST_STATUS with the same value, an extra sweep after a late one.
- [Checks stay valid later](../plan.md#what-exists-in-stage-1). For HOST use `set_driver_ok` with no queue enabled. W-LOP-03, 07 and the saturating load run 100 ms and more, so read the record as a stream.
- The time bound of the sweep in W-LOP-14 and 17 holds without a saturating load.
- W-FWK-03 allows these undefined symbols: the two access functions, `memcpy`, `memmove`, `memset`, `memcmp`. It reads the objects of the `gcc` preset.

## Checked by

The rows themselves cannot pass yet. READY means: frozen, all self-tests green,
`NOT_RUN` shown, and no forbidden file opened.
