"""Acceptance checks SLF-01 and SLF-04 to SLF-08 of docs/automation.md. Each one
plants a condition in a small project and runs the real job runner on it."""

import json
import os
import shutil
import subprocess
import sys

import pytest

from nict import jobs, tables
from nict.results import InfrastructureError, Result, State, exit_code, job_verdicts, pytest_id

PYTHON_SAMPLE = """\
import pytest
from nict.results import InfrastructureError

def test_passes(): pass
def test_fails(): assert 1 + 1 == 3
@pytest.mark.skip(reason="planted")
def test_skips(): pass
def test_loses_its_guest(): raise InfrastructureError("the guest is gone")
@pytest.mark.timeout(1)
def test_hangs():
    while True: pass
@pytest.mark.parametrize("value", ["a::b", "c/d.py"])
def test_with_odd_name(value): pass
"""
# Hides one test from the run, but not from the listing.
DROP_ONE = """\
def pytest_collection_modifyitems(config, items):
    if not config.option.collectonly:
        items[:] = [item for item in items if item.name != "test_passes"]
"""
CTEST_SAMPLE = """\
cmake_minimum_required(VERSION 4.2)
project(sample LANGUAGES NONE)
enable_testing()
add_test(NAME passes COMMAND true)
add_test(NAME fails COMMAND false)
add_test(NAME skips COMMAND sh -c "exit 77")
set_tests_properties(skips PROPERTIES SKIP_RETURN_CODE 77)
add_test(NAME missing COMMAND /no/such/program)
"""
CTEST_PRESETS = {
    "version": 10,
    "configurePresets": [
        {"name": "slf", "generator": "Ninja", "binaryDir": "${sourceDir}/build"},
    ],
    "testPresets": [
        {"name": "slf", "configurePreset": "slf", "execution": {"noTestsAction": "error"}},
    ],
}


@pytest.fixture
def pytest_exit(tmp_path):
    config = (jobs.ROOT / "pyproject.toml").read_text(encoding="utf-8")
    (tmp_path / "pyproject.toml").write_text(config)
    (tmp_path / "test_sample.py").write_text(PYTHON_SAMPLE)

    def run(selection: str) -> int:
        return exit_code(jobs.run_pytest("slf", ["-k", selection], tmp_path))

    return run


@pytest.fixture
def ctest_exit(tmp_path):
    (tmp_path / "CMakeLists.txt").write_text(CTEST_SAMPLE)
    (tmp_path / "CMakePresets.json").write_text(json.dumps(CTEST_PRESETS))
    subprocess.run(["cmake", "--preset", "slf"], cwd=tmp_path, check=True, capture_output=True)

    def run(selection: str) -> int:
        return exit_code(jobs.run_ctest("slf", ["-R", selection], tmp_path))

    return run


@pytest.mark.parametrize(
    ("selection", "code"),
    [
        pytest.param("passes or odd_name", 0, id="all-pass"),
        pytest.param("passes or fails", 1, id="SLF-01-one-fails"),
        pytest.param("no_such_test", 2, id="SLF-04-empty-selection"),
        pytest.param("skips", 2, id="SLF-07-only-skipped"),
        pytest.param("passes or skips", 2, id="AUT-31-one-skipped"),
        pytest.param("passes or guest", 2, id="AUT-32-guest-lost"),
        pytest.param("fails or guest", 2, id="higher-code-wins"),
        pytest.param("hangs", 2, id="test-deadline"),
    ],
)
def test_pytest_verdict(pytest_exit, selection, code):
    assert pytest_exit(selection) == code


@pytest.mark.parametrize(
    ("selection", "code"),
    [
        pytest.param("passes", 0, id="all-pass"),
        pytest.param("passes|fails", 1, id="SLF-01-one-fails"),
        pytest.param("no_such_test", 2, id="SLF-04-empty-selection"),
        pytest.param("skips", 2, id="SLF-07-only-skipped"),
        pytest.param("missing", 2, id="AUT-04-program-missing"),
    ],
)
def test_ctest_verdict(ctest_exit, selection, code):
    assert ctest_exit(selection) == code


def test_slf_06_selected_test_without_result(pytest_exit, tmp_path):
    assert pytest_exit("passes or odd_name") == 0
    (tmp_path / "conftest.py").write_text(DROP_ONE)
    assert pytest_exit("passes or odd_name") == 2


def test_a_report_of_an_earlier_run_is_not_used(pytest_exit, tmp_path):
    assert pytest_exit("passes") == 0
    (tmp_path / "conftest.py").write_text(
        "import os\ndef pytest_collection_modifyitems(config):\n"
        "    if not config.option.collectonly: os._exit(0)\n"
    )
    assert pytest_exit("passes") == 2


def run_sh_job(*arguments: str, path: str | None = None) -> subprocess.CompletedProcess[str]:
    env = {**os.environ, "PATH": path or os.environ["PATH"]}
    env.pop("NICT_SUMMARY", None)
    command = [sys.executable, "-m", "nict.jobs", *arguments]
    return subprocess.run(command, env=env, capture_output=True, text=True, check=False)


def test_slf_05_missing_tool_is_named(tmp_path):
    for tool in ("cmake", "ctest", "ninja", "gcc-15", "g++-15"):
        (tmp_path / tool).symlink_to(str(shutil.which(tool)))
    (tmp_path / "ninja").unlink()
    done = run_sh_job("gcc", path=str(tmp_path))
    assert done.returncode == 2
    assert "missing tool: ninja" in done.stdout


@pytest.mark.parametrize(
    "arguments",
    [["no-such-job"], ["stage", "99"], ["stage"], ["stage", "zero"], []],
    ids=" ".join,
)
def test_unknown_work_is_an_error(arguments):
    assert run_sh_job(*arguments).returncode == 2


@pytest.mark.parametrize(
    ("outcomes", "code"),
    [
        (["success", "success"], 0),
        (["success", "failure"], 1),
        (["success", "skipped"], 2),
        (["success", "cancelled"], 2),
        (["failure", "skipped"], 2),
        (["success"], 2),
        (["success", ""], 2),
    ],
)
def test_slf_08_gate(outcomes, code):
    needs = {f"job{number}": {"result": outcome} for number, outcome in enumerate(outcomes)}
    assert exit_code(job_verdicts(["job0", "job1"], needs)) == code


@pytest.mark.parametrize(
    ("job", "outcome", "passed", "code"),
    [
        ("gcc", "skipped", "true", 0),
        ("gcc", "skipped", "false", 2),
        ("gcc", "skipped", "", 2),
        ("gcc", "cancelled", "true", 2),
        ("gcc", "failure", "true", 1),
        ("gcc", "", "true", 2),
        ("gcc", None, "true", 2),
        ("lint", "skipped", "true", 2),
    ],
)
def test_the_gate_accepts_only_the_jobs_of_a_short_run_as_skipped(
    monkeypatch, job, outcome, passed, code
):
    """AUT-50. The other jobs succeed."""
    needs = {name: {"result": "success"} for name in tables.listed_jobs()}
    del needs[job]
    if outcome is not None:
        needs[job] = {"result": outcome}
    monkeypatch.setenv("NICT_NEEDS", json.dumps(needs))
    monkeypatch.setenv("NICT_PASSED", passed)
    assert exit_code(jobs.run_gate([])) == code


def test_a_failed_job_hides_behind_no_mark(monkeypatch):
    needs = {name: {"result": "skipped"} for name in tables.listed_jobs()}
    monkeypatch.setenv("NICT_NEEDS", json.dumps(needs))
    monkeypatch.setenv("NICT_PASSED", "true")
    bad = [result.test for result in jobs.run_gate([]) if result.state is not State.PASS]
    assert bad == ["lint", "selftest", "static", "trace"]


def test_gate_without_any_input_is_an_error(monkeypatch):
    monkeypatch.delenv("NICT_NEEDS", raising=False)
    assert exit_code(jobs.run_gate([])) == 2


def test_a_slow_job_of_ci_warns(monkeypatch, tmp_path, capsys):
    monkeypatch.setenv("NICT_SUMMARY", str(tmp_path / "summary.md"))
    monkeypatch.setenv("GITHUB_ACTIONS", "true")
    # `stage 1` runs all jobs one after the other, so it has no such limit.
    for title, seconds, warned in (
        ("gcc", 481, True),
        ("gcc", 480, False),
        ("stage 1", 481, False),
    ):
        jobs.report(title, [Result(test="one", state=State.PASS)], seconds)
        printed = capsys.readouterr().out
        assert (f"::warning::{title} took more than 8 minutes" in printed) == warned
        assert ("WARNING" in (tmp_path / "summary.md").read_text()) == warned


def test_no_result_is_an_error():
    assert exit_code([]) == 2
    assert exit_code([Result(test="one", state=State.PASS)]) == 0


def test_job_list_may_not_be_empty_or_repeat(tmp_path):
    listing = tmp_path / "jobs.txt"
    for content in ("# nothing\n", "lint\nlint\n", "gcc\ngcc code\n", "gcc cod\n"):
        listing.write_text(content)
        with pytest.raises(InfrastructureError):
            tables.listed_jobs(listing)
    listing.write_text("# comment\nlint\n\ngcc code\n")
    assert tables.listed_jobs(listing) == ["lint", "gcc"]
    assert tables.code_jobs(listing) == ["gcc"]


def test_pytest_id_matches_the_report_name():
    assert pytest_id("tests/a/test_b.py::TestC::test_d[x::y/z.py]") == (
        "tests.a.test_b.TestC::test_d[x::y/z.py]"
    )
