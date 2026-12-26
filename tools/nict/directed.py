"""The command `directed`: the witnesses of tests/directed in the preset `candidate`
(docs/automation.md, Results). A row without a test, without a neighbor or without
something to run on is an ERROR with its name."""

import os
import re
import subprocess
from collections.abc import Callable, Sequence
from pathlib import Path

from nict import tables
from nict.results import InfrastructureError, Result, State

PRESET = "candidate"
STAGE = 2
# tests/directed/CMakeLists.txt writes the libraries that it did not find, and the lowest
# stage of those that it found.
MISSING_PARTS = Path("build") / PRESET / "directed-missing.txt"
BUILT_STAGE = Path("build") / PRESET / "directed-stage.txt"
# The gate has a part that no row of the tables describes.
GATE_ROWS = {1: ("GATE-01",)}
# Rows about the structure of the source. The job `static` runs them.
STRUCTURE = "W-FWK-"
# The row about the computing time. The job `rv32` runs it (tools/nict/timing.py).
IMAGE = ("W-LOP-05",)
# In the name of a parametrized test the row comes behind a slash. A dot in front of that
# belongs to a rehearsal of tests/rehearsal, which is no run of the row.
# CTest reads this, too, and knows no other kind of group.
PARAMETERS = r"^([^./]*/)?"
ROW = re.compile(PARAMETERS + r"((?:W_[A-Z]{3}|GATE)_\d{2})")

RunTests = Callable[[str, Sequence[str], Path], list[Result]]


def rows(stage: int, *, core_only: bool, directory: Path = Path("docs/verification")) -> list[str]:
    """The witnesses up to this stage that `directed` runs."""
    listed = tables.rows(stage, "witnesses.md", core_only=core_only, directory=directory)
    selected = [row for row in listed if not row.startswith((STRUCTURE, *IMAGE))]
    return selected + [row for first, names in GATE_ROWS.items() if first <= stage for row in names]


def row_of(test: str) -> str:
    """The row of a test. Its suite has the name of the row, with underscores."""
    match = ROW.search(test)
    return match[2].replace("_", "-") if match else ""


def missing_tests(wanted: Sequence[str], tests: Sequence[str]) -> list[Result]:
    """Every row needs a test and a neighbor. The tables give the gate no neighbor."""
    results = []
    for row in wanted:
        own = [test for test in tests if row_of(test) == row]
        neighbors = [test for test in own if ".Neighbor" in test]
        if len(own) == len(neighbors):
            results.append(Result(test=row, state=State.ERROR, reason="row without a test"))
        if not neighbors and not row.startswith("GATE-"):
            results.append(Result(test=row, state=State.ERROR, reason="row without a neighbor"))
    return results


def missing_parts(directory: Path) -> list[str]:
    """Configures the preset and returns the libraries that do not exist yet."""
    report = directory / MISSING_PARTS
    report.unlink(missing_ok=True)
    command = ["cmake", "--preset", PRESET]
    if subprocess.run(command, cwd=directory, check=False).returncode != 0:
        raise InfrastructureError(f"cannot configure the preset {PRESET}")
    if not report.exists():
        raise InfrastructureError(f"{report} was not written")
    return [part for part in report.read_text(encoding="utf-8").strip().split(";") if part]


def rows_beyond(stage: int, wanted: Sequence[str], directory: Path) -> list[Result]:
    """The rows of a later stage than the one that is built."""
    known = rows(stage, core_only=False, directory=directory / "docs/verification")
    reason = f"NOT_RUN: firmware and device model have stage {stage}"
    return [
        Result(test=row, state=State.ERROR, reason=reason) for row in wanted if row not in known
    ]


def run_rows(wanted: Sequence[str], run_tests: RunTests, directory: Path = Path()) -> list[Result]:
    if "NICT_CHECK_OFF" in os.environ:
        raise InfrastructureError("NICT_CHECK_OFF is set, so a check would be left out")
    if missing := missing_parts(directory):
        reason = f"NOT_RUN: there is no CMake library {', '.join(missing)}"
        return [Result(test=row, state=State.ERROR, reason=reason) for row in wanted]
    build = ["cmake", "--build", "--preset", PRESET]
    if subprocess.run(build, cwd=directory, check=False).returncode != 0:
        return [Result(test=f"{PRESET}: build", state=State.FAIL, reason="does not build")]
    stage = int((directory / BUILT_STAGE).read_text(encoding="utf-8"))
    beyond = rows_beyond(stage, wanted, directory) if stage < STAGE else []
    built = [row for row in wanted if row not in {result.test for result in beyond}]
    if not built:
        return beyond
    suites = "|".join(row.replace("-", "_") for row in built)
    results = run_tests(PRESET, ["-R", f"{PARAMETERS}({suites})"], directory)
    return results + missing_tests(built, [result.test for result in results]) + beyond


def run_directed(selection: Sequence[str], run_tests: RunTests) -> list[Result]:
    known = rows(STAGE, core_only=False)
    if unknown := [row for row in selection if row not in known]:
        return [Result(test=row, state=State.ERROR, reason="no such row") for row in unknown]
    return run_rows(selection or known, run_tests)
