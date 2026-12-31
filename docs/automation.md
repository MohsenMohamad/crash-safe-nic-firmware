# Automation

This file defines the Python test package, continuous integration (CI), result
handling and the own runner. The [verification plan](verification/plan.md)
defines test levels L0 to L9 and seed sets. The [toolchain](toolchain.md)
defines versions. Times are targets or initial choices, not measurements.

## Entry points

| Command | Effect |
| --- | --- |
| `ci/run.sh <job>` | Runs one CI job |
| `ci/run.sh stage <n>` | Runs the gate of a [stage](plan.md) |
| `nict rules` | Compares the rule IDs of the specification with `trace.csv` |
| `nict run <suite>`, `nict replay <file>` | Runs a suite, repeats a replay file |
| `nict bisect <file>` | Finds the first bad commit |
| `nict trace <file>` | Prints the firmware trace as a [timeline](#trace-timeline) |
| `nict report` | Rebuilds results store and dashboard |

- **AUT-01** Every job is one `ci/run.sh` call in the pinned container, locally and in CI.
- **AUT-02** An unknown job, a missing tool or a job that is not built yet exits 2.
- **AUT-03** A job that executed no test or check exits 2.
- **AUT-04** A selected test without a result makes the job exit 2.

Exit codes: 0 all passed, 1 a test failed, 2 infrastructure error. The higher
code wins.

## Test package

The package is `tools/nict`. Guest tests are in `tests/guest`, tests of the
package itself in `tests/selftest`.

| Class | Responsibility |
| --- | --- |
| `GuestVm` | Controls QEMU, runs commands over a serial agent, dumps guest tasks |
| `NicProcess` | Starts the device model, waits until it is ready, collects trace and core dump |
| `MgmtClient` | Speaks the [mailbox](spec/management.md#mailbox) protocol, including repetition |
| `TrafficGenerator` | Sends and captures numbered frames at the model's wire port |
| `FaultInjector` | CPU restart, firmware hang, lost event, DMA delay, link change, process kill |
| `ArtifactCollector` | Writes one directory per attempt |
| `Testbed` | Owns start order and teardown of the objects above |

Fixtures: `image` checks the image digests once per session. `guest` boots one
guest per module. `testbed` reloads the driver and restores the default policy
for each test, once stage 6 has built the mailbox.

- **AUT-10** The agent never uses the network under test.
- **AUT-11** A failed or erroneous test discards its guest. The next test boots a new one.
- **AUT-12** Each worker has its own guest, sockets and temporary directory. A module stays on one worker.
- **AUT-13** Teardown leaves no process of the test alive.

Markers: `smoke`, `nightly`, `soak`, `update`, `quarantine`, `req("ID")`. pytest
runs in strict mode, so an unknown marker is an error.

## Timeouts and hangs

| Deadline | Value | Result when it expires |
| --- | ---: | --- |
| Step, waiting for the device | 10 s | FAIL |
| Guest boot | 120 s | ERROR |
| Agent heartbeat | 10 s | ERROR |
| Test | 300 s, a witness 600 s | ERROR |
| Job | Twice the tier budget, at most 350 min hosted | Job cancelled, red |

- **AUT-20** Every wait polls a condition until a deadline. Fixed sleeps are not used.
- **AUT-21** `NICT_TIME_SCALE` scales all deadlines except the job limit.
- **AUT-22** On expiry, evidence is collected before any process is killed.

Order: QEMU state, guest task list, trace and panic record from retained RAM,
core dump of the NIC process. Then the process group gets SIGTERM, and SIGKILL
after 5 s. A driver may wait forever for a control command. Deadlines are
therefore kept outside the guest.

## Results

| State | Meaning |
| --- | --- |
| PASS | All checks ran and held |
| FAIL | A check failed, the NIC process or guest kernel crashed, or a step deadline expired |
| ERROR | No verdict: guest or tool lost, setup failed, work left incomplete |
| SKIP | Not executed, with a reason |

- **AUT-30** FAIL and ERROR make the job red.
- **AUT-31** In CI, a SKIP counts as ERROR.
- **AUT-32** A lost QEMU or agent gives ERROR if the test had not already failed.
- **AUT-33** No test is retried automatically.
- **AUT-34** One diagnostic rerun is allowed. It is stored as attempt 2 and does not change the verdict.

A frozen check that has no firmware or device model to run on is ERROR with the
reason `NOT_RUN`. `ci/run.sh directed` runs the witnesses of `tests/directed` in
the build preset `candidate`. While the CMake targets `firmware`, `model` and
`machine` are not all there, it reports `NOT_RUN` for each selected row, with exit
code 2. The target property `NIC_STAGE` gives the stage of each of them, and a target
without it has stage 1. A row of a later stage than the lowest one is `NOT_RUN` too.
Stage 3 comes in parts, and `NIC_PART` gives the last part that `firmware`, `model`,
`machine` and `adapter` have. A row of a later part than the lowest one is `NOT_RUN`.
The rows that need the device process with the firmware are in `tests/process`. They run
with `directed` too, which then builds the guest image. The jobs `gcc`, `clang` and
`sanitize-1` run the witnesses of every closed stage and of the qualified parts of stage 3,
core and extended, and a row that is missing there is an ERROR. `guest-smoke` runs the rows
of `tests/process`. So `directed` is never in `ci/jobs.txt`. The qualification of a stage or
part adds its rows to these jobs.

`ci/run.sh defects` applies each patch of `tests/defects` to a copy of the source.
It passes if the intended check fails first and the neighbor passes. A patch that is
missing, no longer applies or does not build is an ERROR. For a defect of CHK-MEM the
sanitizers of the preset `sanitize` are the check, and the place of the first wrong
access must be the intended one.
For a defect with `batches` in the list, the random host must find it too, in each of 20
batches. A batch is 8 seeds of 2,500 steps, because each seed leaves out some families.
A defect of the random host itself names a run of it instead of tests. A defect of CHK-COST
names two recordings of the job `rv32`: with the defect only the first one has a pass over
its limit.

CTest and pytest exit 0 if every test was skipped. The job therefore counts the
results in the XML reports.

CTest runs one test per CPU at the same time. So a test does not write a file or use
a port that another test can use, and its result does not depend on the wall clock.

### Artifacts

| File | Content |
| --- | --- |
| `manifest.json` | Commit, local changes, image digest, build ID, command lines, seed, profile |
| `reproduce.sh` | Repeats the failure |
| `replay.jsonl` | Original and shrunk operations, if the suite has them |
| `registers.jsonl` | Device access trace, in the format of a [saved run](../host/random/README.md#saved-run) |
| `firmware.bin` | The 8 KiB of [retained RAM](spec/management.md#retained-ram-layout), with firmware trace and panic record |
| `wire.pcap` | Frames on the wire port, from stage 3 on |
| `*.log`, `core` | Model, QEMU and guest output, core dump |

- **AUT-35** Every failure has one directory with these files. A pass keeps only its result record.
- **AUT-36** A directory above 50 MB loses its core dump, then its logs, never the other files.

Directories expire after 14 days, because the free plan has [500 MB of artifact
storage](https://docs.github.com/en/actions/reference/limits).

### Computing time

`docs/timing.md` shows how close the firmware is to its [time
limits](spec/firmware.md#computing-time). The job `rv32` measures the image on
recorded runs, writes the page to `build/reports/rv32/timing.md` and compares it with
the committed one. A difference fails, and so does a cost over a limit. Nobody edits
the page by hand: a change copies the new one.

Each failure names the rule, the handler, what the pass handled, the limit and the cost. The
device accesses of the longest such pass are in the `registers.jsonl` of its recording in
the reports of the job. A recording in which the native build breaks a rule fails with that
rule, and its passes are measured too.

The page begins with these statements: the numbers are measurements of the image
that the pinned compiler builds from this tree, the reference CPU is an assumption,
and the longest *measured* pass is not a proven worst case. Then follows one table:

| Work | Instructions | Accesses | Cost µs | Limit µs | Margin µs | Input |
| --- | ---: | ---: | ---: | ---: | ---: | --- |
| CTRL | 11,309 | 143 | 127.39 | 100.00 | −27.39 | RSS_CONFIG, 309 bytes, status 0 |

This example is the longest CTRL pass at the end of stage 2.

- The rows are the eight handlers in the order of their priority, the idle pass, the pass after a failed hardware check, and the start sequence with its limit of 10,000.00 µs. A row without a measurement is an ERROR.
- A row shows the pass with the highest cost. If two are equal, the one with more instructions counts, then the first one in the order of the recordings.
- Two decimals are exact, because one instruction costs 0.01 µs. The margin is the limit minus the cost.
- *Input* says what the pass handled, as the measuring tool read it from the accesses.

## CI tiers

| Tier | Trigger | Jobs | Budget |
| --- | --- | --- | ---: |
| T0 | Manual, before a push | `lint`, `gcc` | 2 min |
| T1 change | Pull request, push to `main`, daily at 02:17 UTC on `main` | Table below | 15 min |
| T2 nightly | Daily at 02:17 UTC on `main` | `random` (L4), `sweep` (restart sweep), `explore` (L5), `rv32-full` (L7), `guest-full` (L8), `performance` (L9), `coverage`, `defects-part`, `fuzz` (from stage 2), `report` | 3 h |
| T3 weekly | Weekly or manual, own runner | `stress` seed set, `soak` (guest suite repeated for 1 h), `defects-full`, `mutation` (from stage 8), `newest` (newest compilers and guest kernel, never blocks) | 6 h |

Of the jobs of T2, `random` and `fuzz` exist so far. They are a part of the daily run of
`ci.yml`. `random` runs the qualification set, and `gate` does not wait for them.

| T1 job | Checks |
| --- | --- |
| `lint` | Format, Python, shell and Ansible lint, document links, version table, register and settings headers, actions lockfile |
| `capability`, `selftest` | [Capability tests](toolchain.md#capability-tests), [acceptance checks](#acceptance-checks) |
| `gcc`, `clang` | Build, L1 to L3 |
| `tidy-<n>` | clang-tidy, each job on its share of the files |
| `sanitize-<n>` | L1 to L3 and the change seed set of L4, with ASan and UBSan, each job its share |
| `cbmc-<n>` | L6: bounded checks on the firmware of closed stages and on samples, each job its share |
| `static` | L0, cppcheck, `-fanalyzer` |
| `rv32` | Build, [size and stack limits](plan.md#limits-of-the-rv32-image). From the [follow-up of stage 2](plan.md#stage-2-follow-up-time-and-tools) on, it runs the image, compares it with the native build and checks the [computing time](#computing-time) |
| `guest-smoke` | Linux boots with `nic_device`, pings, sets a new MAC address and reloads its driver, and the rows of `tests/process`. A second guest runs with `fixed_device` until the card can serve a second connection |
| `trace` | Every rule has one row in `trace.csv`. In a closed stage its tests exist. `check_ids` contains the detector of every listed defect |
| `gate` | Result of all jobs above |

- **AUT-40** `gate` always runs and fails unless every T1 job listed in `ci/jobs.txt` succeeded. Skipped and cancelled count as failure, except for a job that a short run leaves out (AUT-50).
- **AUT-41** The fix of a random failure adds its shrunk replay file to the T1 suites.
- **AUT-43** `defects-part` runs all core defects and one seventh of the extended ones, so a week covers all.
- **AUT-44** Each pull request run writes a summary to the job page: tests, coverage change, size, stack and, from the follow-up of stage 2 on, computing time of each handler. Growth of size or stack above 2% of the committed `firmware/rv32/baseline.toml` fails, and so does any difference from the committed [`docs/timing.md`](#computing-time). A pull request that raises a value there states a reason.
- **AUT-45** Every file that is compiled is checked by exactly one of the jobs `tidy-<n>` in `ci/jobs.txt`. Another job there makes the shares smaller. `ci/run.sh tidy` checks all files.
- **AUT-46** A T1 job that takes more than 8 minutes shows a warning on its page, and is made faster before the next stage starts. Hosted machines differ by a factor of almost two, so a job of 8 minutes can already use up the budget.
- **AUT-47** A job `tidy-<n>` leaves out a file that passed before, unless its source, a header, the command, the rules or the image has changed. In the same way, the builds take unchanged objects from ccache. `main` never uses a result from a pull request, because GitHub [keeps their caches apart](https://docs.github.com/en/actions/reference/workflows-and-actions/dependency-caching). The daily run starts without any of this, and `ci/run.sh tidy` checks every file.
- **AUT-48** Every bounded check of `tests/cbmc` runs in exactly one of the jobs `cbmc-<n>` in `ci/jobs.txt`. The checks of the firmware join them when their stage is closed. `ci/run.sh cbmc [name...]` runs all or the named ones on the firmware of any stage, and reports `NOT_RUN` for a function that does not exist.
- **AUT-49** Every directory of the build is compiled and tested by exactly one of the jobs `sanitize-1`, `sanitize-2` and `sanitize-3`. The first has the witnesses, the third what rehearses them, the second everything else, also a new directory, and the change seed set. `ci/run.sh sanitize` runs all.
- **AUT-50** A pull request skips the jobs marked `code` in `ci/jobs.txt` if a full run has passed with the same code, on `main` or earlier in the same pull request. Everything is code except the Markdown files that none of these jobs reads (`ci/code.sh`). After a full run `gate` stores the hash of the code. It accepts a skipped job only in a pull request, only with this mark and only if the job has the mark `code`. `main` and the daily run skip nothing. There the jobs marked `code` run without the documents, so one that begins to read them fails.
- **AUT-42** T2 runs the qualification seed set and new seeds derived from its run number.

`gate` is the only check that blocks a merge. A red T2 or T3 blocks closing a
[stage](plan.md). Hosted jobs may run for at most [6
hours](https://docs.github.com/en/actions/reference/limits). Schedules can start
late, and in public repositories they stop after [60 days without
activity](https://docs.github.com/en/actions/reference/workflows-and-actions/events-that-trigger-workflows).
The dashboard therefore shows the age of the last run.

## Results store

Each job writes `results.jsonl`. The `report` job stores the files on a
`results` branch and imports them into SQLite. Its commits carry the name of the
repository owner. Workflows have read-only permission by default. Only this job
and the release workflow can write to the repository, and only `image.yml` can
publish the project image. None of them runs for pull requests. T3 results are imported by hand.

| Table | Columns |
| --- | --- |
| `run` | `id` key, `tier`, `job`, `runner`, `commit`, `variant`, `image_digest`, `start_utc`, `duration_s`, `status` |
| `result` | `id` key, `run_id`, `test_id`, `attempt`, `state`, `seed`, `profile`, `duration_s`, `reason` |
| `failure` | `result_id` key, `signature`, `kind`, `parts`, `replay_path`, `bundle_url` |
| `signature` | `hash` key, `version`, `alias_of`, `first_commit`, `last_commit`, `bug_id` |
| `metric` | `run_id`, `name`, `workload`, `unit`, `value` |
| `coverage_bin` | `run_id`, `bin_group`, `bin`, `hits` |
| `defect_trial` | `run_id`, `defect_id`, `batch`, `expected_check`, `found_check`, `operations` |
| `quarantine` | `test_id` key, `bug_id`, `expires_utc` |

- **AUT-50** Importing a file twice changes nothing.
- **AUT-51** A store rebuilt from all files equals the store built step by step.

## Failure signature

A signature groups failures that look alike. It is computed after shrinking.

1. Choose `kind`, first match: `infra` if the state is ERROR, `sanitizer`, `crash`, `guest` (kernel warning or panic), `check`, `timeout`.
2. Take the parts:

| Kind | Parts |
| --- | --- |
| `sanitizer`, `guest` | Message, top three functions |
| `crash` | Signal name, top three functions |
| `check` | Check ID, field, kind of the last operation in the shrunk replay |
| `timeout` | Awaited condition, FW_STATE |
| `infra` | Component, step |

3. Functions: use kernel functions for `guest`, otherwise functions from project sources. Remove arguments and suffixes such as `.constprop.0`.
4. Message and field: cut at the first `'`, replace hexadecimal and then decimal numbers by `#`, trim spaces. Other parts keep their digits.
5. Write `-` for a missing part. Join `sig1`, kind and parts with `|`.
6. The signature is the first 12 hexadecimal digits of its SHA-256.

- **AUT-60** Seed, address, line number, path, time and process ID do not change a signature.
- **AUT-61** `parts` stores the values of step 2 unchanged, so a new algorithm version can recompute every signature.

Groups that belong together are joined by hand with `alias_of`.

### Example

| Run | Seed | Report | Top functions |
| --- | ---: | --- | --- |
| A | 4711 | `index 16 out of bounds for type 'mac [16]'` at `0x5618…` | `settings_add_mac`, `ctrl_mac_table_set`, `loop_run_pass` |
| B | 90210 | `index 22 out of bounds for type 'struct mac[16]'` at `0x55f0…` | Same, with `.constprop.0` on the first |
| C | 4711 | `index 9 out of bounds for type 'uint16_t [4]'` | `settings_add_vlan`, `ctrl_vlan_add`, `loop_run_pass` |

A and B give the same text:

```text
sig1|sanitizer|index # out of bounds for type|settings_add_mac|ctrl_mac_table_set|loop_run_pass
A, B: dc68c42ec085      C: 37ee52d46af0
```

## Bisection

`nict bisect` repeats the replay file twice at both end commits, then drives
`git bisect run`. Firmware comes from the old commit, the test engine from the
current one.

| Outcome | Exit code for git |
| --- | ---: |
| Pass | 0, good |
| Same signature | 1, bad |
| Anything else, including a failed build | 125, skip |

- **AUT-66** A new signature in T2 starts shrinking and bisection once, with a limit of 30 minutes. This applies to failures with a replay file only.
- **AUT-65** Bisection stops if an end commit is not reproducible.

## Trace timeline

`nict trace` prints the [256 records](spec/firmware.md#trace-and-panic-record) that the
firmware keeps. A replay of the random host saves the two files that it needs:

```sh
build/gcc/host/random/random_host run --profile small --seeds 2 --steps 3 --record
build/gcc/host/random/random_host replay build/random-host/small-2/record.jsonl --save build/run
PYTHONPATH=tools python3 -m nict trace build/run/firmware.bin
```

```text
build/run/firmware.bin: 6 records written, 6 kept
build/run/registers.jsonl: 237 entries

    seconds  record  firmware trace                                          device record
   0.000000                                                                  CPU starts: cause = power-on (0)
   0.000000       0  CPU start: cause = power-on (0)
   0.000001                                                                  FEAT_DRIVER_LOW becomes 0x470020
   0.000001                                                                  FEAT_DRIVER_HIGH becomes 0x10200001
   0.000001                                                                  HOST_STATE becomes 2
   0.000001                                                                  event HOST is set
   0.000001                                                                  frame 0 arrives, settings generation = 0
   0.000001       1  event served: event = FATAL (0)
   0.000002       2  event served: event = HOST (1)
   0.000003                                                                  frame 0 is dropped: MODE
   0.000007       3  event served: event = LINK (7)
   0.000021                                                                  CC_SEQ becomes 1
   0.000021                                                                  CC_STATE becomes 0x40001
   0.000021                                                                  event CTRL is set
   0.000021       4  control command: class = 4, command = 0 (VQ_PAIRS_SET)
   0.000021       5  command completed: status = OK (0)
   0.000023                                                                  event CTRL is set
   0.010000                                                                  TIMER_ON becomes 0
   0.010000                                                                  event TIMER is set
   0.020000                                                                  TIMER_ON becomes 0
   0.020000                                                                  event TIMER is set
```

The input is always the whole retained RAM. A `registers.jsonl` in the same directory
joins the timeline, without the accesses, the passes and the reads of the configuration
space. `--all` shows these too.

Since part 2 of stage 3 an entry has a last field, `guest`, with the number of the chain or
an address of the guest. A record without it is read as well, and its lines then say
`a chain`.

- The time is TIME_US in seconds. It wraps after 4,294.967295 s, and a line says so.
- A trace record has the time at which its pass began, not the time of the action.
- At the same microsecond the device comes first, then the firmware, each in its own order. A change therefore stands above the record of the pass that serves it.

| Exit code | Meaning |
| ---: | --- |
| 0 | Every record is good |
| 1 | Something is damaged. Each problem is listed with its place, and the good records are still shown |
| 2 | The file cannot be read |

A damaged record is shown as its eight bytes, without an interpretation. This covers an
unknown code and an argument or queue that the specification does not allow. An image of
the wrong size, a wrong magic and a device record that was cut off are damage too. With a
device record, each trace record must also be the one that the device saw, with the time
of its pass.

A full trace writes the next record over the oldest one. If the CPU stops in between, the
oldest record is a mixture. Its time then usually shows it, and the record is *in doubt*.
Only the device record can tell for certain.

## Record of the device process

`adapter/nic_device` writes one JSON object for each line, with the events of
`adapter/fixed_device` and their fields. These differ or are new:

| Event | When | Fields |
| --- | --- | --- |
| `control` | A status byte has become visible to the guest | Those of `fixed_device`, then `status`, the byte |
| `clock_cut` | The guest clock was [cut](spec/behavior.md#time-and-order) | `ns` |
| `queue` | At SIGTERM, one line for each virtqueue in ascending order, after all other lines | `queue`, `fetched`, `returned`, `discarded` |

```text
{"event":"control","class":1,"command":1,"length":6,"data":"525400123456","status":0}
{"event":"queue","queue":0,"fetched":104,"returned":104,"discarded":0}
```

The three numbers count chains since the start of the process, over every connection and
reset, and do not wrap. A chain is *fetched* in step 4 of its [life](spec/device-interface.md#chains-and-dma).
It is *returned* when its used index is visible, and *discarded* as QUE-09 says. The process
does not wait for chains at SIGTERM, so a chain in flight is missing in both. Without one,
`fetched` = `returned` + `discarded`. A chain that is fetched again after a stop counts
again.

## Packet capture

`--capture <file>` makes `adapter/nic_device` and `random_host replay` write every frame at
the cable of the device to a pcap file. Wireshark and tcpdump open it. The option changes
nothing else in a run.

| Field | Value |
| --- | --- |
| File header, 24 bytes, little-endian | Magic `0xA1B23C4D`: times in nanoseconds. Version 2.4, two words 0, longest frame 65,535, link type 1 (Ethernet) |
| Record header, 16 bytes | Virtual time as u32 seconds and u32 nanoseconds, then twice the frame length |
| Order | As the frames happen. A received frame has the time of its arrival, a sent one the time at which its last bit has left. A frame that the device drops is included |

The first frame at 25,000 µs with 60 bytes begins with these 40 bytes:

```text
4d 3c b2 a1 02 00 04 00 00 00 00 00 00 00 00 00 ff ff 00 00 01 00 00 00
00 00 00 00 40 78 7d 01 3c 00 00 00 3c 00 00 00
```

## Recorded runs

The job `rv32` shows that the RV32 image makes the same device accesses as the native
build. It first records runs of the native build on the device model. Then it runs the
image in Unicorn, which has no device: the recording answers every read. Each access
must have the order, address, width and value of the recorded one (CHK-DIFF). A CPU
restart is a part of the recording and happens right after the same access.

The runs are in `tests/rv32/recordings.cpp`. Together they reach every handler, every
control command with both statuses, refused hardware and CPU restarts. A run that no
longer reaches one of them is an ERROR.

The first difference ends the run and is a FAIL. It names the pass, the function, both
accesses and the command that repeats it. This one is from an image that leaves out a
write, with line breaks added:

```text
CHK-DIFF | CPU start 1, pass 8, in firmware_pass:
native build: entry 102, 32-bit write of HOST_STATUS := 0x00000001 |
image: 32-bit write of WDOG_FEED := 0x00000001 | repeat: ci/run.sh rv32 watchdog
```

An image that traps, waits at the wrong place or executes 1,000,000 instructions without
a device access fails in the same way. So does a recording that is damaged, cut short or
without any access. The images in `tests/rv32/planted` have one planted fault each. Every
one must be found, and for the reason of its fault.

| File in `build/reports/rv32` | Content |
| --- | --- |
| `passes.csv` | One row for each pass: recording, CPU start, number, handler, instructions, accesses, input and cost in units of 10 ns |
| `longest.json` | For each handler the pass with the highest cost, the most instructions and the most accesses |
| `<recording>/` | After a failure, the image and its `registers.jsonl` |

The number 0 stands for the start sequence. A pass that a CPU restart cuts off has no row.

## Flaky tests

A test is *flaky* if one build and one seed give different states.

- **AUT-70** A flaky test of any level except L8 is a defect and cannot be quarantined.
- **AUT-71** A quarantined guest test runs and is reported, but does not fail the job.
- **AUT-72** A quarantine needs a bug ID and ends after 14 days.

## Dashboard and bugs

The dashboard is one static HTML page: state and age of each tier, new, known
and returning signatures, empty coverage bins, defect matrix, slowest tests,
quarantine age and metrics per commit.

Bugs are files, `docs/bugs/BUG-nnn.md`. Automation opens no issues.

A bug file has: ID, state, signature and class (firmware, model, test,
specification, environment). Reproduction command and shrunk operations.
Expected result with its rule, and actual result. First bad commit, root cause
and why it was found late. Fix commit and regression test.

States: New, Reproduced, Root-caused, Fixed, Verified, Closed. Also Rejected and
Duplicate.

- **AUT-75** Verified means that the regression test fails before the fix and passes after it.

## Own runner

Ansible configures one virtual machine for T3.

| Role | Content |
| --- | --- |
| `base` | Runner user without sudo, updates, time service |
| `container` | Container engine, pinned project image |
| `runner` | GitHub runner, hash checked |
| `hygiene` | Disk cleanup and health timers |

- **AUT-80** A second run of the playbook reports `changed=0`.
- **AUT-81** The `runner` role stops if the repository is public.
- **AUT-82** The registration token is entered at run time and never stored or logged.

A pull request to a public repository could run foreign code on the machine.
GitHub therefore [advises
against](https://docs.github.com/en/actions/reference/security/secure-use) that
use. The runner serves only a private mirror, on schedule or by hand, without
secrets. Access to the container engine equals root access, so the machine has
no other use.

## Acceptance checks

The `selftest` job plants each condition. SLF-15 and SLF-16 need a disposable
machine and run when a role changes.

| ID | Planted condition | Required result |
| --- | --- | --- |
| SLF-01 | One failing test among passing ones | Exit 1, job red |
| SLF-02 | QEMU killed after all checks so far held | ERROR, exit 2, no process left |
| SLF-03 | NIC process aborts | FAIL with kind `crash` |
| SLF-04 | Selection that matches nothing, in CTest and pytest | Exit 2 |
| SLF-05 | A required tool removed from `PATH` | Exit 2, tool named |
| SLF-06 | One selected test removed from the report | Exit 2 |
| SLF-07 | Only skipped tests | Exit 2 |
| SLF-08 | `gate` script given a skipped or a cancelled job | Exit 2 |
| SLF-09 | Guest command that never returns, agent alive | FAIL at the step deadline, all artifacts present |
| SLF-10 | First attempt fails, second passes | Verdict FAIL |
| SLF-11 | Runs A, B and C of the example | A equals B, C differs |
| SLF-12 | One JSONL file imported twice | Store unchanged |
| SLF-13 | Known bad commit in a small test history | Named by bisection. A commit that does not build is skipped |
| SLF-14 | Failing test with expired quarantine | Exit 1 |
| SLF-15 | Playbook run twice, and once with an append task | `changed=0`, then a change |
| SLF-16 | `runner` role given a public repository | Role stops |
| SLF-17 | `reproduce.sh` of a stored failure | Same signature |
