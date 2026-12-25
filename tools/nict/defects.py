"""The command `defects`: applies each planted defect of a stage to a copy of the
source, and compares what fails with what must fail (docs/verification/detectors.md,
Qualification rules). Only a defect whose intended check fails first counts as
caught. Everything else is reported as what it is."""

import os
import re
import shutil
import subprocess
import tempfile
import tomllib
from collections.abc import Callable, Mapping, Sequence
from dataclasses import dataclass
from pathlib import Path

from nict import directed, structure
from nict.lint import tracked_files
from nict.results import NO_VERDICT, InfrastructureError, Result, State

STAGE = 1
DIRECTORY = Path("tests/defects")
PROGRAM = Path("build") / directed.PRESET / "tests/directed/directed_tests"
TEST_TIMEOUT_S = 300

VIOLATION = re.compile(
    r"^CHECK (?P<check>CHK-[A-Z]+) \| (?P<rule>[^|]+) \| entry (?P<entry>\d+) at \d+ ns"
    r" \| (?P<field>[^|]+) \|.*$",
    re.MULTILINE,
)
TRIGGER = re.compile(r"^TRIGGER (?!missing)", re.MULTILINE)


@dataclass(frozen=True, slots=True, kw_only=True)
class Defect:
    name: str
    trigger: str
    neighbor: str
    check: str
    places: tuple[tuple[str, str], ...]  # rule and field
    masked: str = ""

    @property
    def is_structural(self) -> bool:
        return self.trigger.startswith(directed.STRUCTURE)


@dataclass(frozen=True, slots=True, kw_only=True)
class Run:
    """What one test printed, and how it ended. No code means that it hung."""

    code: int | None
    output: str

    @property
    def violations(self) -> list[re.Match[str]]:
        # gtest prints them in the order of the entries.
        return list(VIOLATION.finditer(self.output))


class MissedError(Exception):
    """The run gave a verdict, and it is not the intended one."""


def read_defects(stage: int, directory: Path = DIRECTORY) -> dict[str, Defect]:
    listed = tomllib.loads((directory / f"stage{stage}.toml").read_text(encoding="utf-8"))
    defects = {}
    for name, entry in listed.items():
        places = [entry, *([entry["or"]] if "or" in entry else [])]
        defects[name] = Defect(
            name=name,
            trigger=entry["trigger"],
            neighbor=entry.get("neighbor", ""),
            check=entry["check"],
            masked=entry.get("masked", ""),
            places=tuple((place["rule"], place["field"]) for place in places),
        )
    return defects


# How a run is judged


def judge_trigger(defect: Defect, run: Run) -> str:
    """Returns the violation that caught the defect."""
    if run.code is None:
        raise MissedError(f"{defect.trigger} did not end")
    if lost := NO_VERDICT.search(run.output):
        raise InfrastructureError(f"{defect.trigger} has no verdict: {lost[1]}")
    if run.code not in (0, 1):
        raise MissedError(f"{defect.trigger} crashed with code {run.code}")
    if not TRIGGER.search(run.output):
        raise InfrastructureError(f"the trigger of {defect.trigger} did not happen")
    if not run.violations:
        verdict = "passes" if run.code == 0 else "fails, but no check does"
        raise MissedError(f"{defect.trigger} {verdict}")
    first = run.violations[0]
    rivals = [v for v in run.violations if v["entry"] == first["entry"]]
    for violation in rivals:
        if not _is_intended(defect, violation):
            raise MissedError(f"another check failed first: {violation[0]}")
    return first[0]


def _is_intended(defect: Defect, violation: re.Match[str]) -> bool:
    return violation["check"] == defect.check and any(
        violation["rule"] == rule and violation["field"].startswith(field)
        for rule, field in defect.places
    )


def judge_neighbor(defect: Defect, run: Run) -> None:
    if run.code != 0 or run.violations:
        first = run.violations[0][0] if run.violations else f"code {run.code}"
        raise MissedError(f"the neighbor {defect.neighbor} fails: {first}")
    if not TRIGGER.search(run.output):
        raise InfrastructureError(f"the neighbor {defect.neighbor} did not run")


# The copy of the source


class Workspace:
    """A copy of the repository. One defect at a time is applied to it."""

    def __init__(self, root: Path, files: Sequence[str], directory: Path) -> None:
        self._root = root
        self._files = files
        self.directory = directory
        self.reset()

    def reset(self) -> None:
        """Restores the source. Keeps the build, so that the next one is short."""
        for name in self._files:
            original, copy = self._root / name, self.directory / name
            if not copy.exists() or original.read_bytes() != copy.read_bytes():
                copy.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy(original, copy)
        known = set(self._files)
        for path in list(self.directory.rglob("*")):
            name = str(path.relative_to(self.directory))
            if path.is_file() and not name.startswith("build/") and name not in known:
                path.unlink()

    def apply(self, patch: Path) -> None:
        if not patch.exists():
            raise InfrastructureError(f"NOT_RUN: there is no patch {patch.name}")
        # Outside a repository git applies to the files as they are.
        done = subprocess.run(
            ["git", "apply", "--whitespace=nowarn", str(patch.resolve())],
            cwd=self.directory,
            env={**os.environ, "GIT_CEILING_DIRECTORIES": str(self.directory.parent)},
            capture_output=True,
            text=True,
            check=False,
        )
        if done.returncode != 0:
            raise InfrastructureError(f"{patch.name} does not apply: {done.stderr.strip()}")

    def build(self) -> None:
        build = ["cmake", "--build", "--preset", directed.PRESET]
        done = subprocess.run(
            build, cwd=self.directory, capture_output=True, text=True, check=False
        )
        if done.returncode != 0:
            print(done.stdout + done.stderr)
            raise InfrastructureError("the source with this patch does not build")

    def run(self, test: str, checks_off: Sequence[str] = ()) -> Run:
        env = {key: value for key, value in os.environ.items() if key != "NICT_CHECK_OFF"}
        if checks_off:
            env["NICT_CHECK_OFF"] = ",".join(checks_off)
        try:
            done = subprocess.run(
                [self.directory / PROGRAM, f"--gtest_filter={test}"],
                cwd=self.directory,
                env=env,
                capture_output=True,
                text=True,
                timeout=TEST_TIMEOUT_S,
                check=False,
            )
        except subprocess.TimeoutExpired:
            return Run(code=None, output="")
        return Run(code=done.returncode, output=done.stdout + done.stderr)


def run_witness_defect(defect: Defect, workspace: Workspace, patches: Path) -> str:
    workspace.apply(patches / f"{defect.name}.patch")
    workspace.build()
    masked = [defect.masked] if defect.masked else []
    caught = judge_trigger(defect, workspace.run(defect.trigger, masked))
    judge_neighbor(defect, workspace.run(defect.neighbor, masked))
    others = workspace.run(defect.trigger, [defect.check]).violations
    found = ", ".join(sorted({violation["check"] for violation in others})) or "no other check"
    return f"{caught} (without {defect.check}: {found})"


def run_structure_defect(defect: Defect, workspace: Workspace, patches: Path) -> str:
    workspace.apply(patches / f"{defect.name}.patch")
    results = structure.run_static([], workspace.directory)
    failed = [result for result in results if result.state is not State.PASS]
    if errors := [result for result in failed if result.state is State.ERROR]:
        raise InfrastructureError(errors[0].reason)
    if not failed:
        raise MissedError(f"{defect.trigger} passes")
    _, field = defect.places[0]
    if failed[0].test != defect.trigger or not failed[0].reason.startswith(field):
        raise MissedError(f"another check failed first: {failed[0].test}: {failed[0].reason}")
    if len(failed) > 1:
        raise MissedError(f"another check fails as well: {failed[1].test}: {failed[1].reason}")
    workspace.reset()
    workspace.apply(patches / f"{defect.name}-neighbor.patch")
    for result in structure.run_static([], workspace.directory):
        if result.state is not State.PASS:
            raise MissedError(f"the neighbor fails: {result.test}: {result.reason}")
    return f"{failed[0].test}: {failed[0].reason}"


def check_clean_source(defects: Sequence[Defect], workspace: Workspace) -> None:
    """Rule 1: without a defect the witness and its neighbor pass."""
    if missing := directed.missing_parts(workspace.directory):
        raise InfrastructureError(f"NOT_RUN: there is no CMake library {', '.join(missing)}")
    workspace.build()
    tests = {t for d in defects if not d.is_structural for t in (d.trigger, d.neighbor)}
    for test in sorted(tests):
        run = workspace.run(test)
        if run.code != 0 or not TRIGGER.search(run.output):
            raise InfrastructureError(f"{test} does not pass on the clean source")


def run_defects(selection: Sequence[str], root: Path = Path(), stage: int = STAGE) -> list[Result]:
    directory = root / DIRECTORY
    defects = read_defects(stage, directory)
    if unknown := [name for name in selection if name not in defects]:
        return [Result(test=n, state=State.ERROR, reason="no such defect") for n in unknown]
    wanted = [defects[name] for name in selection or defects]
    patches = (directory / f"stage{stage}").resolve()
    without = [d for d in wanted if not (patches / f"{d.name}.patch").exists()]
    results = [
        Result(
            test=defect.name,
            state=State.ERROR,
            reason=f"NOT_RUN: there is no {DIRECTORY}/stage{stage}/{defect.name}.patch",
        )
        for defect in without
    ]
    planted = [defect for defect in wanted if defect not in without]
    if not planted:
        return results
    with tempfile.TemporaryDirectory(prefix="defects-") as temporary:
        files = tracked_files() if root == Path() else _all_files(root)
        workspace = Workspace(root, files, Path(temporary) / "source")
        try:
            check_clean_source(planted, workspace)
        except InfrastructureError as error:
            return results + [
                Result(test=d.name, state=State.ERROR, reason=str(error)) for d in planted
            ]
        for defect in planted:
            results.append(_run_one(defect, workspace, patches))
            workspace.reset()
    return results


def _run_one(defect: Defect, workspace: Workspace, patches: Path) -> Result:
    run: Callable[[Defect, Workspace, Path], str] = (
        run_structure_defect if defect.is_structural else run_witness_defect
    )
    try:
        caught = run(defect, workspace, patches)
    except MissedError as problem:
        return Result(test=defect.name, state=State.FAIL, reason=str(problem))
    except InfrastructureError as error:
        return Result(test=defect.name, state=State.ERROR, reason=str(error))
    print(f"{defect.name} caught: {caught}")
    return Result(test=defect.name, state=State.PASS)


def _all_files(root: Path) -> list[str]:
    return [
        str(path.relative_to(root))
        for path in sorted(root.rglob("*"))
        if path.is_file() and path.relative_to(root).parts[0] != "build"
    ]


def problems_of_the_list(
    defects: Mapping[str, Defect], detectors: Mapping[str, str], rows: Sequence[str]
) -> list[str]:
    """The list names every defect of the stage, with the check of its row."""
    problems = [f"{name}: not in the list" for name in rows if name not in defects]
    for name, defect in defects.items():
        if name not in rows:
            problems.append(f"{name}: no row of this stage")
        elif detectors[name] != defect.check:
            problems.append(f"{name}: {defect.check}, but the row names {detectors[name]}")
    return problems
