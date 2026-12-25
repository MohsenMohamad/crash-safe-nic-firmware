# Engineering standards

These rules apply to every change. The column *From* names the
[stage](plan.md) in which a rule starts to block. Versions are in the
[toolchain](toolchain.md) and jobs in [automation](automation.md).

## Firmware

| Rule | Checked by | From |
| --- | --- | ---: |
| All mutable state in one structure. No heap, recursion or variable-length arrays | L0 checks, compiler | 1 |
| Only `hal` touches device addresses, one access per statement | L0 lint | 1 |
| A module calls only modules above it in the [module table](spec/firmware.md#structure) | L0 call graph | 1 |
| A handler never waits, and stays within 256 device accesses | Observer in the device model | 1 |
| A handler stays within 20,000 instructions | RV32 build | 7 |
| Host data is copied once, then the copy is checked and used | Read counter of the command window | 2 |
| Cognitive complexity of a function is at most 25 | clang-tidy | 1 |
| A comment gives the reason or the rule ID, not a description of the code | Review | 1 |

MISRA C:2025 and CERT C are used as guides. The project does not claim
compliance: MISRA C:2025 covers C up to C18, and this firmware is C23. Stage 1
adds the list of adopted rules with the tool that checks each one. Every
exception in the code has a written reason.

## Memory order

The firmware never reads or writes rings. The order of memory accesses between
the device and a real guest is handled by the functions of rule VHU-07 in
`adapter/`. They are reviewed by hand, also in the compiled code, because no test
here can show a weak barrier.

## Verification

| Rule | From |
| --- | ---: |
| The [roles](verification/plan.md#independence) are separate, and expected results are frozen first | 1 |
| Each planted defect is caught by its named check, and its legal neighbor passes | 1 |
| Fuzzing runs sequences of operations against the reference model | 2 |
| MC/DC is reported for the firmware. Each gap gets a reason. There is no percentage target | 2 |
| Ten [blind defects](verification/plan.md#blind-defects) after stages 4 and 6 | 4 |
| Mutation testing at the end of a stage or weekly, not for each pull request | 8 |
| Each failure found by fuzzing, mutation or a blind defect adds a permanent check | 2 |

"Every event order" always means every order of the reduced small system.

## Infrastructure

| Rule | From |
| --- | ---: |
| The same command runs locally and in CI, in the same container | 0 |
| One `gate` check blocks a merge. A skipped, missing or empty run is a failure | 0 |
| Workflows have read-only permission by default and are scanned with zizmor | 0 |
| The own runner never serves a public repository | 8 |
| Growth of size or stack needs a written reason | 1 |
| Two firmware builds give identical files | 7 |
| A release has the image, a parts list (SBOM) and a build attestation | 8 |

A bot may propose updates of GitHub Actions and Python packages. Compilers and
test tools follow the [update procedure](toolchain.md#update-procedure).

## Documents

- Each fact has one place. Other files link to it.
- A document states what is true now. History belongs in the decisions.
- A number is a limit, a target or a measurement, and the text says which.
- A report has at most 80 lines, with the results first. Logs stay in CI artifacts.
