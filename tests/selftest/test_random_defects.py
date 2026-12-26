"""A planted defect of level L4 counts as caught only if every batch of the random host
finds it, and a defect of the random host itself only by the intended comparison."""

import dataclasses

import pytest

from nict import defects
from nict.defects import BATCH_SEEDS, BATCHES, Defect, MissedError, Run
from nict.results import InfrastructureError

CHECK = "CHECK CHK-ACK | CTL-20 | entry 9 at 900 ns | CC_DONE | expected 1 | actual 0"
SEED = "PASS seed 17 primary: 20000 steps, 31 episodes, hash 0x1, 0.45 s, 10% illegal"
FAILED = SEED.replace("PASS", "FAIL").replace("17", "31") + f"\n  {CHECK}\n  files: x"

DEFECT = Defect(
    name="X-01",
    stage=2,
    trigger="ROW.Trigger",
    neighbor="ROW.Neighbor",
    check="CHK-ACK",
    places=(("global-buffer-overflow", "firmware/ctrl.c"),),
    in_batches=True,
)
MEMORY = dataclasses.replace(DEFECT, check="CHK-MEM")
OVERFLOW = "SUMMARY: AddressSanitizer: global-buffer-overflow firmware/ctrl.c:251 in copy"


def campaign(found, reason=CHECK, more=()):
    """The output for all seeds. Those in `found` fail."""
    lines = list(more)
    for seed in range(1, BATCHES * BATCH_SEEDS + 1):
        state = "FAIL" if seed in found else "PASS"
        lines.append(f"{state} seed {seed} primary: 2500 steps, 3 episodes")
        if seed in found:
            lines += [f"  {reason}", "  files: x"]
    return Run(code=1, output="\n".join(lines))


ONE_EACH = {batch * BATCH_SEEDS + 1 for batch in range(BATCHES)}


def test_one_seed_of_each_batch_is_enough():
    assert (
        defects.judge_batches(DEFECT, campaign(ONE_EACH)) == "in 20 batches, 1 of 8 seeds or more"
    )
    memory = campaign(ONE_EACH, "crash: exit code 1", [OVERFLOW])
    assert defects.judge_batches(MEMORY, memory)


@pytest.mark.parametrize(
    ("defect", "run", "error", "reason"),
    [
        (DEFECT, campaign(ONE_EACH - {9, 17}), MissedError, "without a finding: 2, 3$"),
        (DEFECT, campaign(ONE_EACH, CHECK.replace("ACK", "BANK")), MissedError, "finding: 1, 2,"),
        (DEFECT, campaign(ONE_EACH, "crash: ended by signal 6"), MissedError, "finding: 1, 2,"),
        (DEFECT, Run(code=2, output=SEED), InfrastructureError, "reports 1 seeds"),
        (DEFECT, Run(code=None, output=""), InfrastructureError, "reports 0 seeds"),
        (
            MEMORY,
            campaign(ONE_EACH, "crash: exit code 1", [OVERFLOW.replace("ctrl", "core")]),
            MissedError,
            "another memory error",
        ),
    ],
)
def test_a_batch_without_a_finding_is_reported(defect, run, error, reason):
    with pytest.raises(error, match=reason):
        defects.judge_batches(defect, run)


SEVENTEEN = "PASS seed 17 primary: 20000 steps, 31 episodes, hash 0x1, 0.45 s"
AGAIN = SEVENTEEN.replace("primary", "primary again").replace("0x1", "0x2")
OTHER = AGAIN.replace("PASS", "FAIL") + "\n  the same seed gave another record in another process"
REPEAT = dataclasses.replace(
    DEFECT,
    trigger="random_host run, seed 17 twice",
    check="CHK-DIFF",
    places=(("BEH-02", "the same seed gave another record"),),
    in_batches=False,
)


def test_two_records_of_one_seed_must_differ():
    run = Run(code=1, output=f"{SEVENTEEN}\n{OTHER}\n")
    assert defects.judge_repeat(REPEAT, run).startswith("the same seed gave another record")


@pytest.mark.parametrize(
    ("lines", "error", "reason"),
    [
        ([SEVENTEEN, AGAIN], MissedError, "both processes give the same record"),
        ([FAILED.replace("31", "17"), OTHER], MissedError, "another failure: CHECK CHK-ACK"),
        ([SEVENTEEN, OTHER.replace("the same", "one")], MissedError, "another failure: one"),
        ([SEVENTEEN], InfrastructureError, "no repeat"),
        ([], InfrastructureError, "no repeat"),
    ],
)
def test_a_repeat_that_shows_nothing(lines, error, reason):
    with pytest.raises(error, match=reason):
        defects.judge_repeat(REPEAT, Run(code=1, output="\n".join(lines)))
