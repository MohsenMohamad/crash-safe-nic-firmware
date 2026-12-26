"""The command `defects`: applies each planted defect of a stage to a copy of the
source, and compares what fails with what must fail (docs/verification/detectors.md,
Qualification rules). Only a defect whose intended check fails first counts as
caught. Everything else is reported as what it is."""

import os
import re
import shutil
import subprocess
import sys
import tempfile
import tomllib
from collections.abc import Callable, Mapping, Sequence
from dataclasses import dataclass, replace
from pathlib import Path

from nict import directed, structure
from nict.lint import tracked_files
from nict.results import NO_VERDICT, InfrastructureError, Result, State

# The stages that have a list of defects.
STAGES = (1, 2)
DIRECTORY = Path("tests/defects")
# The check of the sanitizers. It needs a build of its own.
MEMORY_CHECK = "CHK-MEM"
SANITIZED = "sanitize"
TEST_TIMEOUT_S = 300

VIOLATION = re.compile(
    r"^CHECK (?P<check>CHK-[A-Z]+) \| (?P<rule>[^|]+) \| entry (?P<entry>\d+) at \d+ ns"
    r" \| (?P<field>[^|]+) \|.*$",
    re.MULTILINE,
)
TRIGGER = re.compile(r"^TRIGGER (?!missing)", re.MULTILINE)
IDLE = "nothing to judge for "
# A defect of level L4 is found in every batch. A batch has 20,000 steps, shared among
# several seeds, because each seed leaves out some kinds of operations.
BATCHES = 20
BATCH_SEEDS = 8
BATCH_STEPS = 20_000 // BATCH_SEEDS
RANDOM_HOST = "host/random/random_host"
SEED = re.compile(
    r"^(?:PASS|FAIL|ERROR) seed (?P<seed>\d+) primary: .*$"
    r"(?:\n  (?:CHECK (?P<check>CHK-[A-Z]+) \||(?P<crash>crash: )))?",
    re.MULTILINE,
)
# A defect of the random host itself has seeds as trigger and neighbor.
RANDOM_TRIGGER = "random_host "
# A defect of CHK-COST has recordings of the job `rv32` as trigger and neighbor.
IMAGE_TRIGGER = "rv32 "
OVER_LIMIT = re.compile(
    r"(?P<check>CHK-COST) \| (?P<rule>[^|]+) \| (?P<field>[^|]+) \| expected: .*$", re.MULTILINE
)
REPEATED = re.compile(
    r"^(?P<state>PASS|FAIL|ERROR) seed 17 primary(?P<again> again)?: .*$(?:\n  (?P<reason>.+)$)?",
    re.MULTILINE,
)
# What a sanitizer reports before it ends the program.
MEMORY_ERROR = re.compile(
    r"^SUMMARY: (?P<check>\w+Sanitizer): (?P<rule>[\w-]+) (?P<field>.+)$", re.MULTILINE
)


@dataclass(frozen=True, slots=True, kw_only=True)
class Defect:
    name: str
    stage: int
    trigger: str
    neighbor: str
    check: str
    places: tuple[tuple[str, str], ...]  # rule and field
    masked: str = ""
    in_batches: bool = False
    # The place for a firmware in which every 4th run rotates, if it is another one.
    every4: tuple[str, str] | None = None

    @property
    def is_structural(self) -> bool:
        return self.trigger.startswith(directed.STRUCTURE)

    @property
    def is_of_random_host(self) -> bool:
        return self.trigger.startswith(RANDOM_TRIGGER)

    @property
    def is_witnessed(self) -> bool:
        """A test of tests/directed shows it."""
        return not (self.is_structural or self.is_of_random_host or self.is_of_image)

    @property
    def is_of_image(self) -> bool:
        return self.trigger.startswith(IMAGE_TRIGGER)

    @property
    def preset(self) -> str:
        return SANITIZED if self.check == MEMORY_CHECK else directed.PRESET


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
            stage=stage,
            trigger=entry["trigger"],
            neighbor=entry.get("neighbor", ""),
            check=entry["check"],
            masked=entry.get("masked", ""),
            in_batches=entry.get("batches", False),
            places=tuple((place["rule"], place["field"]) for place in places),
            every4=(entry["every4"]["rule"], entry["every4"]["field"])
            if "every4" in entry
            else None,
        )
    return defects


def defects_up_to(stage: int, directory: Path = DIRECTORY) -> dict[str, Defect]:
    listed: dict[str, Defect] = {}
    for number in STAGES:
        if number <= stage and (directory / f"stage{number}.toml").exists():
            listed |= read_defects(number, directory)
    return listed


# How a run is judged


def judge_trigger(defect: Defect, run: Run) -> str:
    """Returns the violation that caught the defect."""
    if run.code is None:
        raise MissedError(f"{defect.trigger} did not end")
    if defect.check == MEMORY_CHECK:
        return _judge_memory(defect, run)
    for lost in NO_VERDICT.finditer(run.output):
        # A defect can end the work of another check, for example if no command is
        # accepted any more. The intended check has still decided.
        if not run.violations or not _is_idle_rival(defect, lost[1]):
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


def _is_idle_rival(defect: Defect, reason: str) -> bool:
    idle = reason.removeprefix(IDLE)
    return idle != reason and defect.check not in idle


def _judge_memory(defect: Defect, run: Run) -> str:
    """The sanitizer ends the program at the first wrong access. So the test cannot say
    that its trigger happened, and the place of the access has to show it."""
    if run.violations:
        raise MissedError(f"another check failed first: {run.violations[0][0]}")
    error = MEMORY_ERROR.search(run.output)
    if run.code == 0 or not error:
        raise MissedError(f"{defect.trigger} has no memory error, code {run.code}")
    if not _is_intended_error(defect, error):
        raise MissedError(f"another memory error: {error[0]}")
    return error[0]


def _is_intended_error(defect: Defect, error: re.Match[str]) -> bool:
    return any(
        error["rule"] == rule and error["field"].startswith(field) for rule, field in defect.places
    )


def _is_intended(defect: Defect, violation: re.Match[str]) -> bool:
    return violation["check"] == defect.check and any(
        violation["rule"] == rule and violation["field"].startswith(field)
        for rule, field in defect.places
    )


def judge_batches(defect: Defect, run: Run) -> str:
    """Rule 7. The random host cannot leave out a check, so a masked one, which is more
    direct, counts too. A sanitizer ends the process of its seed."""
    wanted = {defect.check, defect.masked} - {""}
    seeds = {
        int(match["seed"]): match["check"] in wanted
        or (defect.check == MEMORY_CHECK and bool(match["crash"]))
        for match in SEED.finditer(run.output)
    }
    if sorted(seeds) != list(range(1, BATCHES * BATCH_SEEDS + 1)):
        raise InfrastructureError(f"the random host reports {len(seeds)} seeds")
    for error in MEMORY_ERROR.finditer(run.output):
        if not _is_intended_error(defect, error):
            raise MissedError(f"another memory error: {error[0]}")
    batches = [
        [seeds[batch * BATCH_SEEDS + seed + 1] for seed in range(BATCH_SEEDS)]
        for batch in range(BATCHES)
    ]
    if missed := [str(number) for number, found in enumerate(batches, 1) if not any(found)]:
        raise MissedError(f"batches of the random host without a finding: {', '.join(missed)}")
    weakest = min(sum(found) for found in batches)
    return f"in {BATCHES} batches, {weakest} of {BATCH_SEEDS} seeds or more"


def judge_repeat(defect: Defect, run: Run) -> str:
    """Seed 17 twice in two processes: only the comparison of the records may fail."""
    lines = list(REPEATED.finditer(run.output))
    if [bool(line["again"]) for line in lines] != [False, True]:
        raise InfrastructureError("the random host reports no repeat of seed 17")
    first, again = lines
    reasons = [first["reason"] or "", again["reason"] or ""]
    if first["state"] != "PASS":
        raise MissedError(f"another failure: {reasons[0]}")
    if again["state"] == "PASS":
        raise MissedError("both processes give the same record")
    _, field = defect.places[0]
    if not reasons[1].startswith(field):
        raise MissedError(f"another failure: {reasons[1]}")
    return reasons[1]


def judge_cost(defect: Defect, run: Run) -> str:
    """The recording holds the trigger, so a missing one cannot pass as a missed defect: the
    field names what the pass has read."""
    found = list(OVER_LIMIT.finditer(run.output))
    if "CHK-DIFF" in run.output or (run.code != 0 and not found):
        raise MissedError(f"another check failed first in {defect.trigger}, code {run.code}")
    if not found:
        raise MissedError(f"{defect.trigger} has no pass over its limit")
    for problem in found:
        if not _is_intended(defect, problem):
            raise MissedError(f"another pass is over its limit: {problem[0]}")
    return found[0][0]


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

    def build(self, preset: str, target: str = "directed_tests") -> None:
        if not (self.directory / "build" / preset / "CMakeCache.txt").exists():
            self._run_cmake("--preset", preset)
        self._run_cmake("--build", "--preset", preset, "--target", target)

    def _run_cmake(self, *arguments: str) -> None:
        done = subprocess.run(
            ["cmake", *arguments], cwd=self.directory, capture_output=True, text=True, check=False
        )
        if done.returncode != 0:
            print(done.stdout + done.stderr)
            raise InfrastructureError("the source with this patch does not build")

    def run(self, preset: str, test: str, checks_off: Sequence[str] = ()) -> Run:
        program = ["tests/directed/directed_tests", f"--gtest_filter={test}"]
        return self._run_program(preset, program, checks_off)

    def run_batches(self, preset: str) -> Run:
        seeds = ",".join(str(seed + 1) for seed in range(BATCHES * BATCH_SEEDS))
        options = ["--profile", "primary", "--seeds", seeds, "--steps", str(BATCH_STEPS)]
        return self._run_program(preset, [RANDOM_HOST, "run", *options, "--shrink-runs", "0"])

    def run_repeat(self, preset: str, output: Path) -> Run:
        options = ["--profile", "primary", "--seeds", "17", "--output", str(output), "--record"]
        return self._run_program(preset, [RANDOM_HOST, "run", *options])

    def repeat_on_image(self, trigger: str) -> Run:
        """The job of the copy, with the recordings that this defect names."""
        # The path of Python is absolute, so the preset has no say in it.
        return self._run_program("gcc", [sys.executable, "-m", "nict.jobs", *trigger.split()])

    def rotation(self, preset: str) -> int:
        """The rule of LOP-02 that the firmware of a built preset follows."""
        file = self.directory / "build" / preset / "firmware-rotation.txt"
        return int(file.read_text(encoding="utf-8"))

    def replay(self, preset: str, file: Path) -> Run:
        return self._run_program(preset, [RANDOM_HOST, "replay", str(file)])

    def _run_program(
        self, preset: str, command: Sequence[str], checks_off: Sequence[str] = ()
    ) -> Run:
        env = {key: value for key, value in os.environ.items() if key != "NICT_CHECK_OFF"}
        env["PYTHONPATH"] = str(self.directory / "tools")
        if checks_off:
            env["NICT_CHECK_OFF"] = ",".join(checks_off)
        try:
            done = subprocess.run(
                [self.directory / "build" / preset / command[0], *command[1:]],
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
    workspace.build(defect.preset)
    if defect.every4 and workspace.rotation(defect.preset) == 4:
        defect = replace(defect, places=(defect.every4,))
    masked = [defect.masked] if defect.masked else []
    caught = judge_trigger(defect, workspace.run(defect.preset, defect.trigger, masked))
    judge_neighbor(defect, workspace.run(defect.preset, defect.neighbor, masked))
    report = f"{caught} (without {defect.check}: {find_others(defect, workspace)})"
    if defect.in_batches:
        workspace.build(defect.preset, "random_host")
        report += f", {judge_batches(defect, workspace.run_batches(defect.preset))}"
    return report


def run_random_defect(defect: Defect, workspace: Workspace, patches: Path) -> str:
    """The trigger lets the generator decide twice. The neighbor repeats a record, where
    nothing is left to decide."""
    preset = defect.preset
    output = workspace.directory / "build/random"
    workspace.build(preset, "random_host")
    clean = REPEATED.findall(workspace.run_repeat(preset, output).output)
    if [line[0] for line in clean] != ["PASS", "PASS"]:
        raise InfrastructureError("seed 17 and its repeat do not pass on the clean source")
    workspace.apply(patches / f"{defect.name}.patch")
    workspace.build(preset, "random_host")
    caught = judge_repeat(defect, workspace.run_repeat(preset, output))
    neighbor = workspace.replay(preset, output / "primary-17/record.jsonl")
    if neighbor.code != 0 or "result: PASS" not in neighbor.output:
        raise MissedError(f"the neighbor {defect.neighbor} fails: code {neighbor.code}")
    return f"{caught} (without {defect.check}: no other check)"


def run_image_defect(defect: Defect, workspace: Workspace, patches: Path) -> str:
    """The same recordings without the defect have no such pass (rule 1)."""
    for recording in (defect.trigger, defect.neighbor):
        judge_cheap(recording, workspace.repeat_on_image(recording))
    workspace.apply(patches / f"{defect.name}.patch")
    caught = judge_cost(defect, workspace.repeat_on_image(defect.trigger))
    judge_cheap(defect.neighbor, workspace.repeat_on_image(defect.neighbor))
    return f"{caught} (without {defect.check}: no other check)"


def judge_cheap(recording: str, run: Run) -> None:
    if run.code != 0 or OVER_LIMIT.search(run.output):
        raise MissedError(f"{recording} fails without its trigger, code {run.code}")


def find_others(defect: Defect, workspace: Workspace) -> str:
    """Rule 8: what still finds the defect without the intended check."""
    if defect.check == MEMORY_CHECK:
        workspace.build(directed.PRESET)
        run = workspace.run(directed.PRESET, defect.trigger)
    else:
        run = workspace.run(directed.PRESET, defect.trigger, [defect.check])
    names = sorted({violation["check"] for violation in run.violations})
    crash = ["a crash"] if run.code is not None and run.code < 0 else []
    return ", ".join([*names, *crash]) or "no other check"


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
    witnessed = [d for d in defects if d.is_witnessed]
    for preset in sorted({defect.preset for defect in witnessed}):
        workspace.build(preset)
    tests = {(d.preset, test) for d in witnessed for test in (d.trigger, d.neighbor)}
    for preset, test in sorted(tests):
        run = workspace.run(preset, test)
        if run.code != 0 or not TRIGGER.search(run.output):
            raise InfrastructureError(f"{test} does not pass on the clean source")


def run_defects(selection: Sequence[str], root: Path = Path()) -> list[Result]:
    defects = defects_up_to(max(STAGES), root / DIRECTORY)
    if unknown := [name for name in selection if name not in defects]:
        return [Result(test=n, state=State.ERROR, reason="no such defect") for n in unknown]
    wanted = [defects[name] for name in selection or defects]
    without = [d for d in wanted if not (_patches(d, root) / f"{d.name}.patch").exists()]
    results = [
        Result(
            test=defect.name,
            state=State.ERROR,
            reason=f"NOT_RUN: there is no {DIRECTORY}/stage{defect.stage}/{defect.name}.patch",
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
            results.append(_run_one(defect, workspace, _patches(defect, root)))
            workspace.reset()
    return results


def _patches(defect: Defect, root: Path) -> Path:
    return (root / DIRECTORY / f"stage{defect.stage}").resolve()


def _run_one(defect: Defect, workspace: Workspace, patches: Path) -> Result:
    run: Callable[[Defect, Workspace, Path], str] = run_witness_defect
    if defect.is_structural:
        run = run_structure_defect
    elif defect.is_of_random_host:
        run = run_random_defect
    elif defect.is_of_image:
        run = run_image_defect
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
    """The list names every defect of the stage, with the check and the level of its row."""
    problems = [f"{name}: not in the list" for name in rows if name not in defects]
    for name, defect in defects.items():
        if name not in rows:
            problems.append(f"{name}: no row of this stage")
        elif detectors[name] != defect.check:
            problems.append(f"{name}: {defect.check}, but the row names {detectors[name]}")
    return problems
