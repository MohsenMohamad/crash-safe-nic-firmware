# Handoffs

One file for each role of a stage. The stage in work is 3. The files of earlier stages
stay as the record of what each role was told. The [verification
plan](../verification/plan.md#independence) says why the roles are separate.
Everyone may read `docs/spec`, `docs/plan.md`, `docs/standards.md`,
`docs/decisions.md`, `docs/toolchain.md`, `docs/automation.md` and `interface/`.

| Path | [Verification](stage-3-verification.md) | [Random host](stage-3-random-host.md) | [Firmware](stage-3-firmware.md) | [Device model and adapter](stage-3-model.md) | [Qualification](stage-3-qualification.md) |
| --- | --- | --- | --- | --- | --- |
| `docs/verification/plan.md`, `witnesses.md` | Read | Read | **No** | **No** | Read |
| The rest of `docs/verification/` | Read | **No** | **No** | **No** | Read |
| `docs/bugs/` | Read | **No** | **No** | **No** | Read |
| `host/reference`, `host/checks` | Write | Read | **No** | **No** | Read |
| `host/random`, `host/explore` | **No** | Write | **No** | **No** | Read |
| `tests/` | Write | **No** | **No** | **No** | Read |
| `tools/nict/structure.py` | Write | **No** | **No** | **No** | Read |
| `firmware/` | **No** | **No** | Write | **No** | Read |
| `model/`, `adapter/` | **No** | **No** | **No** | Write | Read |
| Handoffs of other roles | Read | **No** | **No** | **No** | Read |

The bug files name tests, checks and planted defects, so they follow the row of
`docs/verification/`.

*No* also covers branches, pull requests, reports and CI logs that show such a
file. The tree is public, so this is a rule of conduct and not a lock. A role that
has opened a forbidden file says so in its report.

The [second reading](stage-3-second-reading.md) is a role of its own. It reads its handoff
and the virtio standard, and nothing else here. Nobody else reads its answers before the
contract role has compared them.

Stage 3 runs in this order. A step starts when the one before it is on `main`. Steps with the
same number run at the same time.

| Step | Part | Who |
| ---: | --- | --- |
| 1 | | The [follow-up of stage 2](../plan.md#computing-time) ends: [checks](follow-up-checks.md) and [firmware](follow-up-firmware.md) |
| 2 | 1 | Verification |
| 2 | 2 | Second reading |
| 3 | 1 | Device model with adapter, firmware. The device model is merged first |
| 4 | 1 | Qualification: Linux joins |
| 5 | 2 | Verification, contract role: comparison with the second reading, then the freeze |
| 6 | 2 | Device model, firmware, random host. The device model is merged first |
| 7 | 2 | Qualification: the driver reload joins |
| 8 | 3 | Verification |
| 9 | 3 | Device model, firmware, random host with the explorer. The device model is merged first |
| 10 | 3 | Qualification of the whole stage |

## For every role

- Record the base commit, and check that `gate` is green on it.
- The specification decides. If it allows two results, stop this item, finish the rest and report the rule, two event orders that differ and both results.
- `interface/` changes only through the contract role. A missing declaration is a question, not a reason for a private header.
- Values such as periods, magics and codes come from the specification. No role copies them from another one.
- Work out every bound, size and literal again by hand before you rely on it, also those in a handoff. A wrong one is a finding.
- Before a pull request is handed over, `lint` and the affected jobs pass in the pinned container.
- End with READY or HOLD, the commands that ran, what did not run, and every open question.
