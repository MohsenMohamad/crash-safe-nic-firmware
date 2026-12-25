"""AUT-48: the bounded checks are complete, each runs in one job, and only a complete
result of CBMC is a verdict."""

import json
import re
import shutil

import pytest

from nict import bounded, jobs, tables, trace
from nict.results import InfrastructureError, State, exit_code

PARTS = ["cbmc-1", "cbmc-2"]
CHECKS = {check.name: check for check in bounded.every_check()}
FIRMWARE = {name for name, check in CHECKS.items() if check.fault is None}


def shares(parts):
    return [name for part in parts for name in (c.name for c in bounded.checks_of(part, [], parts))]


@pytest.mark.parametrize("closed", [1, 2])
@pytest.mark.parametrize("count", [1, 2, 3])
def test_each_check_is_in_one_job_and_the_firmware_from_its_stage_on(monkeypatch, closed, count):
    monkeypatch.setattr(trace, "LAST_CLOSED_STAGE", closed)
    expected = CHECKS.keys() - (FIRMWARE if closed < 2 else set())
    parts = [f"cbmc-{number}" for number in range(1, count + 1)]
    assert sorted(shares(parts)) == sorted(expected)


def test_ci_has_a_job():
    assert any(bounded.PART.fullmatch(job) for job in tables.listed_jobs())


def test_every_function_and_every_fault_has_a_check():
    interface = (jobs.ROOT / "interface/firmware_units.h").read_text()
    functions = set(re.findall(r"\b(ctrl_\w+|settings_\w+)\(", interface))
    assert functions == {target.function for target in bounded.TARGETS.values()}
    samples = (jobs.ROOT / bounded.SAMPLES).read_text()
    [faults] = re.findall(r"enum fault : uint32_t \{(.*?)\}", samples, re.DOTALL)
    assert set(re.findall(r"\w+", faults)) == {c.fault for c in CHECKS.values() if c.fault}


def report(*properties, complete=True):
    result = [{"description": text, "status": status} for text, status in properties]
    return json.dumps([{"result": result}, *([{"cProverStatus": "any"}] if complete else [])])


HOLDS = (bounded.STATUS, "SUCCESS")
FAILS = (bounded.STATUS, "FAILURE")
OTHER = ("a division by zero", "FAILURE")
UNSURE = ("a division by zero", "UNKNOWN")
UNKNOWN = (bounded.STATUS, "UNKNOWN")
NO_FUNCTION = ("no body for callee ctrl_validate", "FAILURE")
NO_HELPER = ("no body for callee memcpy", "FAILURE")


@pytest.mark.parametrize(
    ("name", "output", "state", "reason"),
    [
        ("validate", report(HOLDS), State.PASS, ""),
        ("validate", report(HOLDS, OTHER), State.FAIL, "a division by zero"),
        ("validate", report(HOLDS, UNKNOWN), State.FAIL, bounded.STATUS),
        ("validate", report(NO_FUNCTION, FAILS), State.ERROR, "NOT_RUN: ctrl_validate"),
        ("validate", report(HOLDS, NO_HELPER), State.ERROR, "callee memcpy"),
        ("validate", report(HOLDS, complete=False), State.ERROR, "no result"),
        ("validate", report(), State.ERROR, "no result"),
        ("validate", report(HOLDS)[:-1], State.ERROR, "no complete report"),
        ("validate", "", State.ERROR, "no complete report"),
        ("sample.validate.MASK_IN_16_BITS", report(FAILS), State.PASS, ""),
        ("sample.validate.MASK_IN_16_BITS", report(HOLDS), State.FAIL, "Failed: nothing"),
        ("sample.validate.MASK_IN_16_BITS", report(FAILS, UNSURE), State.PASS, ""),
        ("sample.validate.MASK_IN_16_BITS", report(HOLDS, UNSURE), State.FAIL, "by zero"),
        ("sample.validate.MASK_IN_16_BITS", report(OTHER), State.FAIL, "by zero"),
        ("sample.validate.MASK_IN_16_BITS", report(FAILS, OTHER), State.FAIL, "by zero"),
        ("sample.validate.MASK_IN_16_BITS", report(NO_FUNCTION), State.ERROR, "NOT_RUN"),
    ],
)
def test_verdict(name, output, state, reason):
    found = bounded.verdict(CHECKS[name], output)
    assert found[0] is state
    assert reason in found[1]


@pytest.fixture
def tree(tmp_path, monkeypatch):
    """The project without its firmware."""
    for name in ("interface", "tests/cbmc", "ci"):
        shutil.copytree(jobs.ROOT / name, tmp_path / name)
    monkeypatch.chdir(tmp_path)
    return tmp_path


@pytest.mark.usefixtures("tree")
def test_the_samples_pass_and_a_missing_function_is_not_run():
    assert exit_code(jobs.run_job("cbmc", ["sample.length*"])) == 0
    [result] = jobs.run_job("cbmc", ["length"])
    assert result.state is State.ERROR
    assert "NOT_RUN: ctrl_mac_table_fits does not exist yet" in result.reason


def test_the_firmware_is_checked_once_it_exists(tree):
    (tree / "firmware").mkdir()
    source = tree / "firmware/ctrl.c"
    shutil.copy(tree / bounded.SAMPLES, source)
    assert exit_code(jobs.run_job("cbmc", ["length"])) == 0
    source.write_text(source.read_text().replace("FAULT SOUND", "FAULT LENGTH_IN_32_BITS"))
    assert exit_code(jobs.run_job("cbmc", ["length"])) == 1
    source.write_text("#error it does not compile\n")
    assert exit_code(jobs.run_job("cbmc", ["length"])) == 2


@pytest.mark.usefixtures("tree")
def test_no_result_in_time_is_an_error(monkeypatch):
    monkeypatch.setattr(bounded, "LIMIT_SECONDS", 0.01)
    [result] = jobs.run_job("cbmc", ["sample.length"])
    assert result.state is State.ERROR
    assert "no result within" in result.reason


def test_an_unknown_check_is_an_error():
    with pytest.raises(InfrastructureError, match="nothing"):
        bounded.checks_of("cbmc", ["length", "nothing"], PARTS)
