"""The command `directed`: the witnesses of tests/directed in the preset `candidate`
(docs/automation.md, Results). A row without a test, without a neighbor or without
something to run on is an ERROR with its name."""

import itertools
import os
import re
import subprocess
from collections.abc import Callable, Iterable, Sequence
from pathlib import Path

from nict import tables
from nict.results import InfrastructureError, Result, State

PRESET = "candidate"
STAGE = 3
# Stage 3 comes in parts (docs/handoff/stage-3-verification.md).
PARTS_OF_STAGE_3 = {
    1: (
        *(f"W-RNG-{number:02}" for number in range(1, 31)),
        "W-RNG-32", "W-RNG-34", "W-RNG-35", "W-CTL-24", "W-SET-03", "W-SET-04", "W-SET-05",
        "W-SET-06", "W-SET-07", "W-SET-15", "W-SET-16", "W-SET-20", "W-QUE-01", "W-RAC-20",
        "W-VHU-14", "W-VHU-15", "W-VHU-17", "W-VHU-18", "W-GST-07", "W-CPU-21", "W-LOP-19",
    ),
    2: (
        "W-RNG-31", "W-RNG-33", "W-SET-10", "W-QUE-02", "W-QUE-03", "W-QUE-04", "W-QUE-05",
        "W-QUE-06", "W-QUE-07", "W-QUE-09", "W-QUE-12", "W-QUE-13", "W-QUE-14", "W-QUE-16",
        "W-QUE-20", "W-QUE-21", "W-QUE-22", "W-RAC-01", "W-RAC-02", "W-RAC-03",
        "W-RAC-04", "W-RAC-06", "W-RAC-10", "W-RAC-11", "W-RAC-13", "W-RAC-14", "W-RAC-18",
        "W-RAC-19", "W-RAC-21", "W-RST-01", "W-RST-02", "W-RST-03", "W-RST-06", "W-RST-07",
        "W-RST-08", "W-RST-09", "W-RST-11", "W-LOP-10", "W-LOP-12", "W-CPU-12",
    ),
    3: (
        *(f"W-COA-{number:02}" for number in range(1, 12)),
        "W-SET-08", "W-RAC-05", "W-RAC-16", "W-RST-04",
    ),
}  # fmt: skip
# The qualification of a part raises this number. Up to it, the jobs of CI need the rows.
LAST_QUALIFIED_PART = 3
# tests/directed/CMakeLists.txt writes the libraries that it did not find, and the lowest
# stage and part of those that it found.
MISSING_PARTS = Path("build") / PRESET / "directed-missing.txt"
BUILT_STAGE = Path("build") / PRESET / "directed-stage.txt"
BUILT_PART = Path("build") / PRESET / "directed-part.txt"
# The gate has a part that no row of the tables describes.
GATE_ROWS = {1: ("GATE-01",)}
# Rows about the structure of the source. The job `static` runs them.
STRUCTURE = "W-FWK-"
# The row about the computing time. The job `rv32` runs it (tools/nict/timing.py).
IMAGE = ("W-LOP-05",)
# Rows about the device process, which are tests of pytest.
PROCESS = {
    "W-GST-07": "tests/process/test_w_gst_07.py",
    "W-VHU-17": "tests/process/test_w_vhu_17.py",
}
# These rows have a test of tests/directed, and one with the device process and Linux.
WITH_PROCESS = {"W-RST-08": "tests/process/test_w_rst_08.py"}
# Tests of a row that need a later part than the row itself.
LATER_TESTS = {"W-GST-07": (3, "tests/process/test_packet_capture.py")}
# In the name of a parametrized test the row comes behind a slash. A dot in front of that
# belongs to a rehearsal of tests/rehearsal, which is no run of the row.
# CTest reads this, too, and knows no other kind of group.
PARAMETERS = r"^([^./]*/)?"
ROW = re.compile(PARAMETERS + r"((?:W_[A-Z]{3}|GATE)_\d{2})")

RunTests = Callable[[str, Sequence[str], Path], list[Result]]
RunProcess = Callable[[Sequence[str]], list[Result]]


def rows(stage: int, *, core_only: bool, directory: Path = Path("docs/verification")) -> list[str]:
    """The witnesses up to this stage that `directed` runs."""
    listed = tables.rows(stage, "witnesses.md", core_only=core_only, directory=directory)
    if stage >= 3:
        closed = tables.rows(2, "witnesses.md", core_only=core_only, directory=directory)
        frozen = {*closed, *itertools.chain.from_iterable(PARTS_OF_STAGE_3.values())}
        listed = [row for row in listed if row in frozen]
    selected = [row for row in listed if not row.startswith((STRUCTURE, *IMAGE))]
    return selected + [row for first, names in GATE_ROWS.items() if first <= stage for row in names]


def qualified_rows() -> list[str]:
    """The rows of stage 3 that every build runs. Those about the process are not among them."""
    parts = [rows for part, rows in PARTS_OF_STAGE_3.items() if part <= LAST_QUALIFIED_PART]
    return [row for row in itertools.chain.from_iterable(parts) if row not in PROCESS]


def process_files() -> list[str]:
    """The tests about the process that the job `guest-smoke` runs."""
    parts = [rows for part, rows in PARTS_OF_STAGE_3.items() if part <= LAST_QUALIFIED_PART]
    return files_of(itertools.chain.from_iterable(parts), LAST_QUALIFIED_PART)


def files_of(wanted: Iterable[str], part: int) -> list[str]:
    """The tests about the process for these rows, if this part of stage 3 is built."""
    chosen = list(wanted)
    processes = PROCESS | WITH_PROCESS
    later = [LATER_TESTS[row] for row in chosen if row in LATER_TESTS]
    return [
        *(processes[row] for row in chosen if row in processes),
        *(file for first, file in later if first <= part),
    ]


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


def rows_beyond(stage: int, part: int, wanted: Sequence[str], directory: Path) -> list[Result]:
    """The rows of a later stage or part than the one that is built."""
    known = rows(stage, core_only=False, directory=directory / "docs/verification")
    for number, frozen in PARTS_OF_STAGE_3.items():
        known += frozen if number <= part else ()
    built = f"stage {stage}, part {part} of the next" if part else f"stage {stage}"
    reason = f"NOT_RUN: firmware and device model have {built}"
    return [
        Result(test=row, state=State.ERROR, reason=reason) for row in wanted if row not in known
    ]


def run_rows(
    wanted: Sequence[str], run_tests: RunTests, run_process: RunProcess, directory: Path = Path()
) -> list[Result]:
    if "NICT_CHECK_OFF" in os.environ:
        raise InfrastructureError("NICT_CHECK_OFF is set, so a check would be left out")
    if missing := missing_parts(directory):
        reason = f"NOT_RUN: there is no CMake library {', '.join(missing)}"
        return [Result(test=row, state=State.ERROR, reason=reason) for row in wanted]
    build = ["cmake", "--build", "--preset", PRESET]
    if subprocess.run(build, cwd=directory, check=False).returncode != 0:
        return [Result(test=f"{PRESET}: build", state=State.FAIL, reason="does not build")]
    stage = int((directory / BUILT_STAGE).read_text(encoding="utf-8"))
    part = int((directory / BUILT_PART).read_text(encoding="utf-8"))
    beyond = rows_beyond(stage, part, wanted, directory) if stage < STAGE else []
    not_built = {result.test for result in beyond}
    built = [row for row in wanted if row not in not_built]
    results = []
    if files := files_of(built, part):
        results += run_process(files)
    if suites := [row for row in built if row not in PROCESS]:
        names = "|".join(row.replace("-", "_") for row in suites)
        tests = run_tests(PRESET, ["-R", f"{PARAMETERS}({names})"], directory)
        results += tests + missing_tests(suites, [test.test for test in tests])
    return results + beyond


def run_directed(
    selection: Sequence[str], run_tests: RunTests, run_process: RunProcess
) -> list[Result]:
    known = rows(STAGE, core_only=False)
    if unknown := [row for row in selection if row not in known]:
        return [Result(test=row, state=State.ERROR, reason="no such row") for row in unknown]
    return run_rows(selection or known, run_tests, run_process)
