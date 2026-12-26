# Stage 3: qualification

Run the frozen checks on the merged parts. Read the [common rules](README.md) first.

## After each part

1. `ci/run.sh directed` with the rows of the part, on the clean tree. Each row and neighbor has a result.
2. The guest. Part 1: the smoke test with `nic_device`, ten times in a row. Then one pull request that makes it the device of `guest-smoke`. Part 2: the reload joins. Part 3: with a packet capture that tcpdump reads without an error.
3. A failure of the guest that no directed row shows is the most valuable result of this stage. Report it with its record and capture. It gets a directed row before it gets a repair.
4. One pull request that puts the rows of the part into CI.

A part is open until its guest test passes. The next part starts after that.

## At the end of the stage

1. The [mutation run](#mutation-run) on `firmware/` and `model/`, outside pull requests.
2. One patch in `tests/defects/stage3` for each stage 3 row of the [detectors](../verification/detectors.md) that the mutation run does not replace.
3. The change set of the random host in both profiles with the new minimums, then once the qualification set.
4. E1, E2 and E3 with their report. A limit that was reached is ERROR.
5. The [review of the order functions](../verification/ring-order-review.md) with the real device model, also in the compiled code.
6. Everything of stages 1 and 2 again.
7. The longest wait of the deadlines, next to their [table](../spec/firmware.md#deadlines-in-numbers), and `docs/timing.md` with nine queues.
8. If everything passes, one pull request that closes the stage as in [stage 2](stage-2-qualification.md), and removes `NIC_PART`.
9. A report of at most 80 lines, results first.

## Mutation run

A script in `tools/nict` changes one place of a source file, builds, and runs the frozen
checks until one fails. It knows these changes:

| Change | Example |
| --- | --- |
| Another comparison | `<` for `<=`, `==` for `!=` |
| Another arithmetic or bit operator | `+` for `-`, `&` for `\|` |
| A constant one higher or one lower | 20,000 to 20,001 |
| A condition that is always true, or always false | |
| A statement left out | One device access, one call, one assignment |
| Two neighboring statements exchanged | Two device accesses |

The report names for each change the first check that found it, or *survived*. A survivor
gets a new test, or a reason why nothing can see it. A build that fails is no result. Each
[replaced row](../verification/detectors.md#rows-that-the-mutation-run-replaces) names the
change that stands for it and the check that found it. If there is none, or if another check
found it, the row gets a patch after all.

## On a failure

As in [stage 1](stage-1-qualification.md#on-a-failure).

## Checked by

`ci/run.sh stage 3` exits 0 on a clean checkout in the pinned container.
