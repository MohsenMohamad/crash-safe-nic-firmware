# Stage 1: qualification

Run the frozen checks on the merged firmware and device model. Read the [common
rules](README.md) first. Start when verification, firmware and device model are on
`main`.

## Deliver

1. `ci/run.sh directed` and the extended rows of stage 1 on the clean tree. Each row and neighbor has a result.
2. One patch in `tests/defects/stage1` for each stage 1 row of the [detectors](../verification/detectors.md). It makes the change of the row and nothing else. The [qualification rules](../verification/detectors.md#qualification-rules) decide, including the run with the check switched off.
3. The [gate](../plan.md#stage-1-loop): the longest wait of each event in passes and in virtual time, and the seven lost events.
4. If everything passes, one pull request that makes the rows of stage 1 part of `gcc`, `clang` and `sanitize`, sets the last closed stage in the job `trace` to 1, and enables `ci/run.sh stage 1`. From then on `gate` blocks on them.
5. A report of at most 80 lines, results first.

## On a failure

- Decide whether the firmware, the device model, the test or the specification is wrong, from the record and the rules.
- Report it to the author as rule ID, stimulus, expected and actual result. Leave out names of checks, tests and defects, and test code.
- Do not repair firmware, device model or expected values. A wrong expectation goes back to verification with its cause, a wrong rule to the contract role.
- A row without a result keeps the stage open.

## Checked by

`ci/run.sh stage 1` exits 0 on a clean checkout in the pinned container. The
[rows](stage-1-verification.md#scope) and the count of the gate command agree.
