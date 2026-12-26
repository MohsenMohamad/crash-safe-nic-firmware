"""A run of the random host passes only with a complete report."""

import pytest

from nict import random_host
from nict.results import State

CHECK = "CHECK CHK-ACK | CTL-20 | entry 9 at 900 ns | CC_DONE | expected 1 | actual 0"
SEED = "PASS seed 17 primary: 20000 steps, 31 episodes, hash 0x1, 0.45 s, 10% illegal"
FAILED = SEED.replace("PASS", "FAIL").replace("17", "31") + f"\n  {CHECK}\n  files: x"


@pytest.mark.parametrize(
    ("code", "lines", "states", "reason"),
    [
        (0, [SEED, "result: PASS"], [State.PASS, State.PASS], ""),
        (1, [SEED, FAILED, "result: FAIL"], [State.PASS, State.FAIL, State.FAIL], CHECK),
        (
            2,
            [SEED, "  missing X-01 PROMISC, OK: 3 of 10", "result: ERROR"],
            [State.PASS, State.ERROR],
            "missing X-01 PROMISC, OK: 3 of 10",
        ),
        (0, [SEED], [State.PASS, State.ERROR], "without a complete report"),
        (-6, [SEED], [State.PASS, State.ERROR], "without a complete report"),
        (2, [SEED, "result: PASS"], [State.PASS, State.ERROR], "without a complete report"),
        (0, ["result: PASS"], [State.ERROR], "without a complete report"),
        (2, ["NOT_RUN: the card is not there", "result: ERROR"], [State.ERROR], "without"),
    ],
)
def test_only_a_complete_report_passes(code, lines, states, reason):
    results = random_host.results_of("random change", code, "\n".join(lines) + "\n")
    assert [result.state for result in results] == states
    assert reason in " ".join(result.reason for result in results)
