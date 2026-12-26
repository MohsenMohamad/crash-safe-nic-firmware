# Follow-up of stage 2: firmware within its computing time

Bring the merged firmware within the new limits of the loop. Read the [common
rules](README.md) first. You have the rights of *Firmware* in its table. That
excludes the bug files in `docs/bugs/`, which name tests and checks. Start when the
first pull request of the checks of step 2f is on `main`.

## Scope

- [LOP-02](../spec/firmware.md#loop): every 4th pass that runs a handler rotates.
- [LOP-04](../spec/firmware.md#computing-time): 10 × accesses + instructions ≤ 10,000 in every pass of the RV32 image.
- Nothing else changes: no register, no order of accesses that the specification fixes, no new state that a later stage would need.

## Deliver, in one pull request

1. The rotation.
2. A firmware in which every pass is within the limit, with the compiler flags as they are.
3. `NIC_ROTATION` with the value 4 in the target properties of `firmware`. It says that both rules hold, and the job `rv32` then enforces the limit.
4. The new `docs/timing.md`, copied from `build/reports/rv32/timing.md`, and new values in `firmware/rv32/baseline.toml` if the size grows by more than 2%, with the reason.

The checks accept only the rotation that the property names, so items 1 and 3 belong
together.

## Where the time goes

Measured with the pinned compiler. All four rows are over the limit. The job `rv32` lists
every kind of pass that is.

| Pass | Instructions | Accesses | Cost µs |
| --- | ---: | ---: | ---: |
| RSS_CONFIG, 309 bytes | 11,309 | 143 | 127.39 |
| MAC_TABLE_SET, 16 and 32 entries | 10,682 | 196 | 126.42 |
| MAC_TABLE_SET, 18 and 32 entries | 9,503 | 167 | 111.73 |
| RSS_CONFIG that waits in step 5, its CTRL pass | 9,519 | 139 | 109.09 |

- In each command 3,406 instructions clear the execution byte by byte, in two calls. With a clear by words alone, RSS_CONFIG still costs 101.7 µs in an ordinary pass.
- 2,226 more copy the command window into the copy, byte by byte in a loop.
- The rows are rotating passes that have to search all eight events for theirs. An ordinary pass is 0.28 µs cheaper.
- A trial that changed both reached 89.9 µs for RSS_CONFIG and 89.4 µs for MAC_TABLE_SET, both in an ordinary pass. How you get there is your choice.
- Leave a margin of 5 µs or more. A compiler update moves these numbers.

## Points that follow from the rules

- An execution [ends its pass early](../spec/firmware.md#computing-time) only in step 4 or 5, and a sweep is one pass. So a command that is too slow becomes faster, and is not split.
- FWK-01 still asks for every byte of the state after a start, padding included.
- The functions of `interface/firmware_units.h` keep their limit of 312 rounds.
- The first rotating pass is now run 4, while the software-pending bits of the start are still being served.
- The count of the runs wraps at 2^32, which is a multiple of 4.

## Stop and ask

If a pass cannot get below the limit without a split, a new compiler flag or a change
of the specification.

## Checked by

`gcc`, `clang`, `sanitize`, `static` and `rv32`. Tests of your own in `firmware/tests`
that count on a rotation every 16 passes change with it. If a job fails in a part that
you may not read, report the job and stop there. You then get the failure as rule,
stimulus, expected and actual result.
