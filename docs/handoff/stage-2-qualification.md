# Stage 2: qualification

Run the frozen checks on the merged firmware and device model. Read the [common
rules](README.md) first. Start when verification, device model, firmware and random
host are on `main`.

## Deliver

1. `ci/run.sh directed` on the clean tree, with the core and the extended rows of stage 2. Each row and neighbor has a result, and `NIC_STAGE` is 2 for all three libraries.
2. The bounded checks on the merged `firmware/ctrl.c` and `firmware/settings.c`, with unwinding assertions, each within 300 s. The list of what they do not show is in the [plan](../verification/plan.md#bounded-model-checking). They join the job `static` if the time of the change tier allows, otherwise a job of their own.
3. The change set of the random host: 8 seeds, 20,000 steps, both profiles. Report the count of every bin of X-01 and X-03 and the smallest one. Run seed 17 twice in separate processes and compare the records.
4. The qualification set once, 20 seeds with 200,000 steps, if it ends within 3 hours. It is not part of the gate. Report the minimums that apply.
5. One patch in `tests/defects/stage2` for each stage 2 row of the [detectors](../verification/detectors.md), by its [rules](../verification/detectors.md#qualification-rules). For a row with level L4 that is 20 batches of 20,000 steps. For a row with level L6 the bounded check fails with the patch.
6. Everything of stage 1 again, with W-RAC-12 under the rule of stage 2. Report whether the CTRL case really had one answer and one empty pass.
7. Line, branch and MC/DC coverage of `ctrl.c` and `settings.c`. Each uncovered part gets a disposition. No percentage is a goal.
8. If everything passes, one pull request that makes the rows of stage 2 and the change set part of CI, sets the last closed stage in the job `trace` to 2, enables `ci/run.sh stage 2`, and updates the README. The change tier stays within its [budget](../automation.md#ci-tiers).
9. A report of at most 80 lines, results first.

## Look at these with care

- A row that passes because it ended early. Check that every check of the row saw entries.
- A stimulus outside the limits of the specification. Compare the frozen table of limits with `docs/spec` once more, by hand.
- A bin that is hit only in one profile, or only by a command with a second fault.
- Whether a check of stage 1 was changed other than for the sweep rule of TABLE and W-RAC-12.

## On a failure

As in [stage 1](stage-1-qualification.md#on-a-failure). A mismatch between the device
model and the reference model is a question to the specification first: both are read
from the same text.

## Checked by

`ci/run.sh stage 2` exits 0 on a clean checkout in the pinned container. The
[rows](stage-2-verification.md#scope) and the count of the gate command agree.
