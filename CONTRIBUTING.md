# Contributing

The [specification](docs/spec/README.md) decides what is correct. The
[standards](docs/standards.md) decide what is good enough.

## A change

1. Make one pull request for one purpose. Keep it small enough to review in one sitting.
2. Name the rule IDs that it touches, such as `CTL-13`.
3. If the specification is wrong, change it in the same pull request and add a line to the [decisions](docs/decisions.md).
4. Commit expected results before the firmware code that must meet them.
5. Run `ci/run.sh` with the affected jobs. It needs only Docker, and it builds the pinned image on first use.

## Roles

Firmware is written without reading the tests, the reference model or the
planted defects of the same stage. The [verification
plan](docs/verification/plan.md#independence) describes the roles, and the
[handoffs](docs/handoff/README.md) list what each may read.

## Bugs

Write a bug file as described in
[automation](docs/automation.md#dashboard-and-bugs). A fix needs a test that
fails before it and passes after it.

## Never

- Skip, weaken or retry a test to make it pass.
- Change an expected value without naming the reason in the commit.
- Edit a planted defect after its first campaign.
- Commit a password, a token or a runner registration key.
