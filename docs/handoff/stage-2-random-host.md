# Stage 2: random host

Write the host that drives the device with long random sequences, legal and illegal.
Read the [common rules](README.md) first. Start when the frozen expectations with the
reference model are merged.

You do not decide what is right. The reference model and the checks do, and they
belong to Verification. A sequence that ends in a mismatch is a finding, and not a
reason to change the generator.

## Scope

- [Random host](../verification/plan.md#random-host) with the operations of stage 2, on `interface/testbench.hpp`: control commands, frames, link changes, feature sets, configuration reads, raised and lost events except a lost TIMER, a held old generation and clock steps. Both profiles.
- Every step ends in the checks. The end of an episode is the shutdown that the plan describes.
- Not in stage 2: rings, TX, mailbox, host reset, restarts of the CPU.

## Deliver

1. The generator and the schedule in `host/random`: seeds, illegal share, families, state-aware weights and extremes of the plan. An *episode* begins with a power-on. It chooses features, always with VERSION_1, CTRL_VQ and MQ, and the first TIME_US, TBL_GEN and CC_SEQ. A seed has several episodes, and its steps are the sum.
2. The replay file: format version, engine commit, build ID, profile, concrete operations with their bytes, schedule decisions, final state hash. Reading it back gives the same record. An unknown version, a wrong profile and a cut file are ERROR.
3. Shrinking: cut the tail, then remove operations, values and schedule decisions. A step stays only if the same check fails on the same field. The result is a replay file.
4. A command that runs one seed, a set of seeds or a replay file, and writes the counts of the bins, the minimum activity and the first failure. Too little activity, an empty bin or an unfinished run is ERROR, and never a pass.
5. A libFuzzer harness for sequences of control commands, with the same checks.
6. Tests of your own in `host/random/tests`: equal seed gives an equal file in two processes, shrinking keeps a failure that a small faulty stand-in shows, each kind of damaged replay file.

It joins the job `sanitize` with the change set at the end of stage 2, by
qualification. Give the run time for one seed and profile. The [budget](../automation.md#ci-tiers)
of the change tier is 15 minutes for all jobs together.

## Exact behavior

| Point | Rule |
| --- | --- |
| Tie to the schedule | A decision belongs to an operation and to the number of an access, and not to a time. So it survives the removal of another operation |
| Random numbers | One generator per seed with a fixed algorithm, written in the project. The standard distributions differ between libraries, so they are not used |
| Containers | Nothing that is iterated has an unspecified order |
| Slot | `post_command` only into an empty slot. Until stage 3 the host waits for CC_DONE |
| Limits of a stimulus | Commands of 2 bytes or more, also above 4,096. Frames of 0 to 65,535 bytes, classification 0 to 200 µs in the primary and 0 to 4 µs in the small profile. Link rate of 1,000,000 or more. Features only from the offered set. A held old generation is switched on between passes only |
| Illegal requests | They are legal to send. An impossible call of the test bench is a mistake of the host, ends the run and is ERROR |
| [X-01](../verification/plan.md#mandatory-coverage) | A command with one fault. Choose the command and the fault, then the bytes. Random bytes almost never have one fault only |
| Wrapping count | Choose a valid command, then set bit 31 of one or both counts: 6 · 2^31 is a multiple of 2^32. No other change of one count keeps the length right modulo 2^32 |
| X-03 | Counts 0, 1, capacity − 1, capacity and capacity + 1 for each list on their own |

Free choices: the number and length of episodes, the weights that the plan leaves
open, and everything inside `host/random`.

## Stop and ask

If a bin cannot be reached with legal calls, or a check needs a fact that the record
does not hold.

## Checked by

`gcc`, `clang` and `sanitize` for your own tests, and one seed in both profiles on the
merged tree if firmware and device model are there. READY names the seeds, steps, bins
and run time. Bins that are empty for lack of firmware are open, and not covered.
