# Handoffs

One file for each role of the stage in work. The [verification
plan](../verification/plan.md#independence) says why the roles are separate.
Everyone may read `docs/spec`, `docs/plan.md`, `docs/standards.md`,
`docs/decisions.md`, `docs/toolchain.md`, `docs/automation.md` and `interface/`.

| Path | [Verification](stage-1-verification.md) | [Firmware](stage-1-firmware.md) | [Device model](stage-1-model.md) | [Qualification](stage-1-qualification.md) |
| --- | --- | --- | --- | --- |
| `docs/verification/` | Read | **No** | **No** | Read |
| `tests/`, `host/` | Write | **No** | **No** | Read |
| `tools/nict/structure.py` | Write | **No** | **No** | Read |
| `firmware/` | **No** | Write | **No** | Read |
| `model/` | **No** | **No** | Write | Read |
| Handoffs of other roles | Read | **No** | **No** | Read |

*No* also covers branches, pull requests, reports and CI logs that show such a
file. The tree is public, so this is a rule of conduct and not a lock. A role that
has opened a forbidden file says so in its report.

## For every role

- Record the base commit, and check that `gate` is green on it.
- The specification decides. If it allows two results, stop this item, finish the rest and report the rule, two event orders that differ and both results.
- `interface/` changes only through the contract role. A missing declaration is a question, not a reason for a private header.
- Values such as periods, magics and codes come from the specification. No role copies them from another one.
- Before a pull request is handed over, `lint` and the affected jobs pass in the pinned container.
- End with READY or HOLD, the commands that ran, what did not run, and every open question.
