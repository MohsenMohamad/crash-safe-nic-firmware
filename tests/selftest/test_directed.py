"""The witnesses report NOT_RUN by name until the firmware and the device model
exist, and a row that nobody tests does not pass."""

import shutil

import pytest

from nict import directed, jobs, tables
from nict.results import InfrastructureError, Result, State, exit_code, read_junit

ROWS = ["W-LOP-01", "W-RAC-12", "GATE-01"]
SAMPLE = """\
cmake_minimum_required(VERSION 4.2)
project(sample LANGUAGES C CXX)
enable_testing()
add_library(checks INTERFACE)
foreach(library IN ITEMS {libraries})
  add_library(${{library}} INTERFACE)
endforeach()
add_subdirectory(tests/directed)
"""
# Stands for the test program of the candidate.
CANDIDATE = """\
cmake_minimum_required(VERSION 4.2)
project(sample LANGUAGES NONE)
enable_testing()
file(WRITE "${CMAKE_BINARY_DIR}/directed-missing.txt" "")
foreach(test IN ITEMS {tests})
  add_test(NAME "${test}" COMMAND true)
endforeach()
"""


@pytest.fixture
def project(tmp_path):
    """A project with the presets of this repository and this top-level file."""

    def write(text):
        (tmp_path / "CMakeLists.txt").write_text(text)
        shutil.copy(jobs.ROOT / "CMakePresets.json", tmp_path)
        tests = tmp_path / "tests/directed"
        shutil.copytree(jobs.ROOT / "tests/directed", tests, dirs_exist_ok=True)
        return tmp_path

    return write


@pytest.mark.parametrize(
    ("libraries", "missing"),
    [
        ("", "firmware, model, machine"),
        ("firmware", "model, machine"),
        ("model machine", "firmware"),
        ("firmware model", "machine"),
    ],
)
def test_every_row_is_not_run_without_a_candidate(project, libraries, missing):
    known = directed.rows(1, core_only=False, directory=jobs.ROOT / "docs/verification")
    results = directed.run_rows(known, jobs.run_ctest, project(SAMPLE.format(libraries=libraries)))
    assert [result.test for result in results] == known
    assert {result.state for result in results} == {State.ERROR}
    assert {result.reason for result in results} == {
        f"NOT_RUN: there is no CMake library {missing}"
    }
    assert exit_code(results) == 2


def test_the_jobs_of_ci_need_every_row_of_a_closed_stage(project, monkeypatch):
    """A build that leaves out a row of a closed stage is no verdict."""
    directory = project(CANDIDATE.replace("{tests}", '"W_LOP_01.SevenEvents"'))
    shutil.copytree(jobs.ROOT / "docs/verification", directory / "docs/verification")
    monkeypatch.chdir(directory)
    for preset in ("gcc", "clang", "sanitize"):
        results = jobs.build_and_test(preset, [])
        missing = {r.test for r in results if r.reason == "row without a test"}
        assert missing == set(directed.rows(1, core_only=False)) - {"W-LOP-01"}
        assert exit_code(results) == 2


def run_candidate(directory, tests, wanted):
    text = CANDIDATE.replace("{tests}", " ".join(f'"{test}"' for test in tests))
    (directory / "CMakeLists.txt").write_text(text)
    return directed.run_rows(wanted, jobs.run_ctest, directory)


COMPLETE = [
    "W_LOP_01.SevenEvents",
    "W_LOP_01.NeighborHost",
    "Event/W_RAC_12.Change/HOST",
    "Event/W_RAC_12.NeighborBefore/HOST",
    "GATE_01.LongestWait",
]


def test_all_rows_pass(project):
    assert exit_code(run_candidate(project(""), COMPLETE, ROWS)) == 0


@pytest.mark.parametrize(
    ("left_out", "problem"),
    [
        ("W_LOP_01.SevenEvents", "W-LOP-01: row without a test"),
        ("Event/W_RAC_12.NeighborBefore/HOST", "W-RAC-12: row without a neighbor"),
        ("GATE_01.LongestWait", "GATE-01: row without a test"),
    ],
)
def test_a_missing_row_is_an_error(project, left_out, problem):
    tests = [test for test in COMPLETE if test != left_out]
    results = run_candidate(project(""), tests, ROWS)
    assert exit_code(results) == 2
    problems = [f"{r.test}: {r.reason}" for r in results if r.state is not State.PASS]
    assert problems == [problem]


def test_a_check_that_is_switched_off_gives_no_verdict(project, monkeypatch):
    monkeypatch.setenv("NICT_CHECK_OFF", "CHK-LOOP")
    with pytest.raises(InfrastructureError, match="NICT_CHECK_OFF"):
        run_candidate(project(""), COMPLETE, ROWS)


def test_the_sources_name_every_row():
    text = "".join(path.read_text() for path in (jobs.ROOT / "tests/directed").glob("*.cpp"))
    for row in directed.rows(1, core_only=False, directory=jobs.ROOT / "docs/verification"):
        suite = row.replace("-", "_")
        assert f"({suite}, " in text, row
        assert row.startswith("GATE") or f"({suite}, Neighbor" in text, row


def test_the_rows_of_stage_1():
    """The lists of docs/handoff/stage-1-verification.md."""
    directory = jobs.ROOT / "docs/verification"
    core = directed.rows(1, core_only=True, directory=directory)
    assert sorted(core) == [
        "GATE-01", "W-CPU-17", "W-CPU-19", "W-LOP-01", "W-LOP-02", "W-LOP-03", "W-LOP-07",
        "W-LOP-08", "W-LOP-14", "W-LOP-17", "W-LOP-18", "W-RAC-12",
    ]  # fmt: skip
    everything = directed.rows(1, core_only=False, directory=directory)
    assert sorted(set(everything) - set(core)) == ["W-CPU-08", "W-LOP-09", "W-LOP-11", "W-LOP-16"]
    structure = {"W-FWK-01", "W-FWK-03", "W-FWK-04"}
    defects = {"F-11", "F-37", "F-44", "F-105", "F-109", "F-110", "F-111", "M-69"}
    assert set(tables.core_rows(1, directory)) == set(core) - {"GATE-01"} | structure | defects


REPORT = """\
<testsuite><testcase name="W_LOP_01.X" status="{status}">{failure}
<system-out>[ RUN ] W_LOP_01.X
{output}
</system-out></testcase></testsuite>
"""


@pytest.mark.parametrize(
    ("status", "output", "state", "reason"),
    [
        ("run", "TRIGGER seen", State.PASS, ""),
        ("fail", "Failed\nCHECK CHK-LOOP | LOP-01 | entry 9\nCHECK CHK-TIME | x", State.FAIL,
         "CHECK CHK-LOOP | LOP-01 | entry 9"),
        ("fail", "CHECK CHK-LOOP | x\nNICT_STATE ERROR no `closed`", State.ERROR, "no `closed`"),
        ("fail", "TRIGGER missing: the timer", State.FAIL, "TRIGGER missing: the timer"),
    ],
    ids=["pass", "check", "no-verdict", "no-trigger"],
)  # fmt: skip
def test_what_a_witness_reports(tmp_path, status, output, state, reason):
    failure = '<failure message="Failed"/>' if status == "fail" else ""
    report = tmp_path / "report.xml"
    report.write_text(REPORT.format(status=status, output=output, failure=failure))
    assert read_junit(report, classname=False) == [
        Result(test="W_LOP_01.X", state=state, reason=reason)
    ]
