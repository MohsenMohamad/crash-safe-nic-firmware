"""The job `trace` accepts the rule map of this repository and rejects each way in
which it can be wrong."""

from collections import Counter

import pytest

from nict import trace
from nict.jobs import ROOT
from nict.results import State

ROWS = [
    {"rule_id": "LOP-01", "witness_ids": "W-LOP-01", "check_ids": "CHK-LOOP CHK-REG",
     "defect_ids": "F-73", "levels": "L1 L3"},
    {"rule_id": "LNK-01", "witness_ids": "W-LOP-14 W-LOP-01", "check_ids": "CHK-HOST",
     "defect_ids": "", "levels": "L3"},
]  # fmt: skip
RULES = {"LOP-01": 1, "LNK-01": 1}
WITNESSES = ["W-LOP-01", "W-LOP-14"]
CHECKS = ["CHK-LOOP", "CHK-REG", "CHK-HOST"]
DETECTORS = {"F-73": "CHK-LOOP"}


def changed(index, **fields):
    return [row | fields if i == index else row for i, row in enumerate(ROWS)]


def test_this_repository(monkeypatch):
    monkeypatch.chdir(ROOT)
    results = trace.run_trace([])
    assert [result.state for result in results] == [State.PASS] * 4
    assert len(trace.defined_rules(ROOT / "docs/spec")) > 100


def test_a_correct_map():
    assert list(trace.rule_problems(RULES, ROWS)) == []
    assert list(trace.reference_problems(ROWS, WITNESSES, CHECKS, DETECTORS)) == []


@pytest.mark.parametrize(
    ("rules", "rows", "problem"),
    [
        (RULES | {"LOP-02": 1}, ROWS, "LOP-02: 0 rows in trace.csv"),
        ({"LOP-01": 1}, ROWS, "LNK-01: in trace.csv, but not in the specification"),
        (RULES, [*ROWS, ROWS[0]], "LOP-01: 2 rows in trace.csv"),
        (RULES | {"LOP-01": 2}, ROWS, "LOP-01: defined 2 times"),
        ({}, [], "the specification defines no rule"),
    ],
    ids=["missing", "unknown", "twice", "defined-twice", "empty"],
)
def test_a_rule_without_exactly_one_row(rules, rows, problem):
    assert list(trace.rule_problems(rules, rows)) == [problem]


@pytest.mark.parametrize(
    ("rows", "problem"),
    [
        (changed(0, witness_ids=""), "LOP-01: witness_ids is empty"),
        (changed(0, witness_ids="W-LOP-01 W-LOP-99"), "LOP-01: W-LOP-99 does not exist"),
        (changed(1, check_ids="CHK-LINK"), "LNK-01: CHK-LINK does not exist"),
        (changed(1, defect_ids="F-999"), "LNK-01: F-999 does not exist"),
        (
            changed(0, check_ids="CHK-REG"),
            "LOP-01: CHK-LOOP catches F-73, but check_ids does not name it",
        ),
    ],
    ids=["no-witness", "witness", "check", "defect", "detector"],
)
def test_a_reference_that_leads_nowhere(rows, problem):
    assert list(trace.reference_problems(rows, WITNESSES, CHECKS, DETECTORS)) == [problem]


def test_rules_are_found_in_lists_and_tables(tmp_path):
    (tmp_path / "a.md").write_text(
        "- **LOP-01** Text about **LOP-09** and LNK-07.\n"
        "| VHU-03 (D) | A rule |\n| SYS-03 | A rule |\n| LINK | LOP-08 | no rule |\n"
    )
    assert trace.defined_rules(tmp_path) == Counter(["LOP-01", "VHU-03", "SYS-03"])


TABLE = """\
| ID | Set | Stage | Rules |
| --- | --- | --- | --- |
"""


def test_a_closed_stage_needs_its_tests(tmp_path):
    (tmp_path / "witnesses.md").write_text(
        TABLE + "| W-LOP-01 | C | 1 | x |\n| W-LOP-09 | E | 1 | x |\n| W-LOP-04 | C | 2 | x |\n"
    )
    (tmp_path / "detectors.md").write_text(TABLE + "| F-11 | C | 1 | x |\n")
    tests, defects = tmp_path / "tests/directed", tmp_path / "tests/defects/stage1"
    tests.mkdir(parents=True)
    defects.mkdir(parents=True)
    # A longer number is another row.
    (tests / "loop_test.cpp").write_text("TEST(W_LOP_011, X)")
    assert list(trace.missing_test_problems(0, tmp_path, tmp_path)) == []
    assert list(trace.missing_test_problems(1, tmp_path, tmp_path)) == [
        "W-LOP-01: stage 1 is closed, but no test names it",
        "F-11: stage 1 is closed, but it has no patch",
    ]
    (tests / "loop_test.cpp").write_text("TEST(W_LOP_01, X)")
    (defects / "F-11.patch").write_text("")
    assert list(trace.missing_test_problems(1, tmp_path, tmp_path)) == []
