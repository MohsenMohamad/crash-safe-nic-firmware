# Handoffs

One file for each role of a stage. The stage in work is 2. The files of stage 1 stay
as the record of what each role was told. The [verification
plan](../verification/plan.md#independence) says why the roles are separate.
Everyone may read `docs/spec`, `docs/plan.md`, `docs/standards.md`,
`docs/decisions.md`, `docs/toolchain.md`, `docs/automation.md` and `interface/`.

| Path | [Verification](stage-2-verification.md) | [Random host](stage-2-random-host.md) | [Firmware](stage-2-firmware.md) | [Device model](stage-2-model.md) | [Qualification](stage-2-qualification.md) |
| --- | --- | --- | --- | --- | --- |
| `docs/verification/plan.md`, `witnesses.md` | Read | Read | **No** | **No** | Read |
| The rest of `docs/verification/` | Read | **No** | **No** | **No** | Read |
| `docs/bugs/` | Read | **No** | **No** | **No** | Read |
| `host/reference`, `host/checks` | Write | Read | **No** | **No** | Read |
| `host/random` | **No** | Write | **No** | **No** | Read |
| `tests/` | Write | **No** | **No** | **No** | Read |
| `tools/nict/structure.py` | Write | **No** | **No** | **No** | Read |
| `firmware/` | **No** | **No** | Write | **No** | Read |
| `model/` | **No** | **No** | **No** | Write | Read |
| Handoffs of other roles | Read | **No** | **No** | **No** | Read |

The bug files name tests, checks and planted defects, so they follow the row of
`docs/verification/`.

*No* also covers branches, pull requests, reports and CI logs that show such a
file. The tree is public, so this is a rule of conduct and not a lock. A role that
has opened a forbidden file says so in its report.

Stage 2 runs in this order. A step starts when the one before it is on `main`.

1. Verification.
2. Device model, firmware and random host, each in its own session at the same time. The device model is merged before the firmware.
3. Qualification.

The [follow-up of stage 2](../plan.md#computing-time) has two more, for the computing
time: [checks](follow-up-checks.md), with the rights of Verification, and
[firmware](follow-up-firmware.md), with those of Firmware. The plan gives their order.

## For every role

- Record the base commit, and check that `gate` is green on it.
- The specification decides. If it allows two results, stop this item, finish the rest and report the rule, two event orders that differ and both results.
- `interface/` changes only through the contract role. A missing declaration is a question, not a reason for a private header.
- Values such as periods, magics and codes come from the specification. No role copies them from another one.
- Work out every bound, size and literal again by hand before you rely on it, also those in a handoff. A wrong one is a finding.
- Before a pull request is handed over, `lint` and the affected jobs pass in the pinned container.
- End with READY or HOLD, the commands that ran, what did not run, and every open question.
