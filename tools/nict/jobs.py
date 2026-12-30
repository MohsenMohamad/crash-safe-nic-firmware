"""The CI jobs behind ci/run.sh. Every job returns results, never a bare exit code."""

import json
import os
import shutil
import subprocess
import sys
import time
from collections.abc import Callable, Mapping, Sequence
from dataclasses import dataclass
from functools import partial
from pathlib import Path

from nict import (
    bounded,
    defects,
    directed,
    lint,
    random_host,
    rv32,
    sanitize,
    structure,
    tables,
    tidy,
    trace,
)
from nict.results import (
    InfrastructureError,
    Result,
    State,
    compare_with_selection,
    exit_code,
    job_verdicts,
    pytest_id,
    read_junit,
)

ROOT = Path(__file__).resolve().parents[2]
REPORTS = Path("build/reports")

# pytest: 0 all passed, 1 some failed. CTest: 0 all passed, 8 some failed.
PYTEST_VERDICTS = (0, 1)
CTEST_VERDICTS = (0, 8)

# A job of CI that takes longer has to be made faster (AUT-46).
SLOW_SECONDS = 8 * 60

# A guest has two emulated CPUs, and a hosted runner has four.
GUEST_WORKERS = ("-n", "3")

# These need a queue that stops (part 2 of stage 3) and a second connection (stage 5).
# Until nic_device has them, the tests run with fixed_device.
GUEST_GATE = "tests/guest/test_stage0_gate.py"
NOT_WITH_NIC_DEVICE = (
    f"{GUEST_GATE}::test_traffic_after_a_driver_reload",
    f"{GUEST_GATE}::test_a_new_guest_after_qemu_was_killed",
)


@dataclass(frozen=True, slots=True, kw_only=True)
class Job:
    run: Callable[[Sequence[str]], list[Result]]
    tools: tuple[str, ...]


def run_ctest(preset: str, selection: Sequence[str], directory: Path = Path()) -> list[Result]:
    """Runs the tests of a preset that is already built."""
    ctest = ["ctest", "--preset", preset, *selection]
    listing = subprocess.run(
        [*ctest, "--show-only=json-v1"], cwd=directory, capture_output=True, text=True, check=False
    )
    if listing.returncode != 0:
        raise InfrastructureError(f"CTest cannot list its tests: {listing.stderr.strip()}")
    selected = [test["name"] for test in json.loads(listing.stdout)["tests"]]
    report = _fresh_report(f"ctest-{preset}")
    # Every test is a process of its own and counts simulated time, so they do not
    # disturb each other.
    parallel = ["--parallel", str(os.process_cpu_count() or 1)]
    finished = subprocess.run(
        [*ctest, *parallel, "--output-junit", str(report)], cwd=directory, check=False
    )
    return _collect(finished.returncode, CTEST_VERDICTS, selected, report, classname=False)


def run_pytest(name: str, arguments: Sequence[str], directory: Path = Path()) -> list[Result]:
    pytest = [sys.executable, "-m", "pytest", *arguments]
    listing = subprocess.run(
        [*pytest, "--collect-only", "-q", "--no-header", "-n0"],
        cwd=directory,
        capture_output=True,
        text=True,
        check=False,
    )
    if listing.returncode not in (0, 5):
        raise InfrastructureError(f"pytest cannot list its tests:\n{listing.stdout.strip()}")
    selected = [pytest_id(line) for line in listing.stdout.splitlines() if "::" in line]
    report = _fresh_report(f"pytest-{name}")
    finished = subprocess.run([*pytest, f"--junit-xml={report}"], cwd=directory, check=False)
    return _collect(finished.returncode, PYTEST_VERDICTS, selected, report, classname=True)


def _fresh_report(name: str) -> Path:
    """An old report must never stand in for a run that wrote none."""
    report = (REPORTS / f"{name}.xml").absolute()
    report.parent.mkdir(parents=True, exist_ok=True)
    report.unlink(missing_ok=True)
    return report


def _collect(
    code: int, verdicts: Sequence[int], selected: Sequence[str], report: Path, *, classname: bool
) -> list[Result]:
    ran = read_junit(report, classname=classname) if report.exists() else []
    results = compare_with_selection(selected, ran)
    if code not in verdicts:
        reason = f"the test runner ended with code {code}"
        results.append(Result(test="runner", state=State.ERROR, reason=reason))
    elif code != 0 and all(result.state is State.PASS for result in results):
        reason = "the test runner reports a failure that no test has"
        results.append(Result(test="runner", state=State.ERROR, reason=reason))
    return results


def check(name: str, command: Sequence[str]) -> Result:
    """A tree that cannot be configured has shown nothing, so there is no verdict."""
    finished = subprocess.run(command, check=False)
    if finished.returncode == 0:
        return Result(test=name, state=State.PASS)
    state = State.ERROR if name.endswith(": configure") else State.FAIL
    return Result(test=name, state=state, reason=f"exit code {finished.returncode}")


def run_steps(steps: Mapping[str, Sequence[str]]) -> list[Result]:
    """Runs one after the other and stops at the first failure."""
    results = []
    for step, command in steps.items():
        results.append(check(step, command))
        if results[-1].state is not State.PASS:
            break
    return results


def build_and_test(preset: str, selection: Sequence[str]) -> list[Result]:
    results = run_steps(
        {
            f"{preset}: configure": ["cmake", "--preset", preset],
            f"{preset}: build": ["cmake", "--build", "--preset", preset],
        }
    )
    if results[-1].state is not State.PASS:
        return results
    tests = run_ctest(preset, selection)
    return results + tests + ([] if selection else missing_rows(tests))


def missing_rows(tests: Sequence[Result]) -> list[Result]:
    """The rows of a closed stage and of a qualified part stay in every build of the change tier."""
    needed = directed.rows(trace.LAST_CLOSED_STAGE, core_only=False) + directed.qualified_rows()
    return directed.missing_tests(needed, [test.test for test in tests])


def run_sanitize(selection: Sequence[str]) -> list[Result]:
    """The tests, and behind them the change set of the random host."""
    results = build_and_test(sanitize.PRESET, selection)
    return results if selection else results + change_set(results)


def run_sanitize_part(name: str, selection: Sequence[str]) -> list[Result]:
    """One share of `sanitize`: some directories of the build, with all their tests."""
    build = Path("build") / sanitize.PRESET
    results = run_steps({f"{name}: configure": ["cmake", "--preset", sanitize.PRESET]})
    if results[-1].state is not State.PASS:
        return results
    own = sanitize.directories(name, build)
    targets = [f"{directory}/all" for directory in own]
    command = ["cmake", "--build", "--preset", sanitize.PRESET, "--target", *targets]
    results += run_steps({f"{name}: build {', '.join(own)}": command})
    if results[-1].state is not State.PASS:
        return results
    names = build / f"{name}.txt"
    names.write_text("".join(f"{test}\n" for test in sanitize.tests(name, build)), encoding="utf-8")
    results += run_ctest(sanitize.PRESET, ["--tests-from-file", str(names.absolute()), *selection])
    if selection:
        return results
    if name == sanitize.ROWS:
        return results + missing_rows(results)
    return results + change_set(results)


def change_set(results: Sequence[Result]) -> list[Result]:
    """Says nothing new behind a failure."""
    if any(result.state is not State.PASS for result in results):
        return []
    return random_host.run_set("change", Path("build") / sanitize.PRESET)


def run_process_rows(files: Sequence[str]) -> list[Result]:
    """The rows about the device process with the firmware, in the preset `candidate`."""
    return run_guest_tests("process", files, preset=directed.PRESET, device="nic_device")


def run_guest_smoke(selection: Sequence[str]) -> list[Result]:
    """Linux with the device model and the firmware, and the rows about the device process."""
    built = build_for_guests("gcc", ("fixed_device", "nic_device"))
    if built[-1].state is not State.PASS:
        return built
    card = "--device=build/gcc/adapter/nic_device"
    if selection:
        return built + run_in_guests("guest-smoke", [card, *selection])
    left_out = [f"--deselect={test}" for test in NOT_WITH_NIC_DEVICE]
    fixed = "--fixed-device=build/gcc/adapter/fixed_device"
    return [
        *built,
        *run_in_guests("guest-smoke", [card, *left_out, "tests/guest"]),
        *run_in_guests("guest-smoke-fixed-device", NOT_WITH_NIC_DEVICE),
        *run_in_guests("guest-smoke-rows", [card, fixed, *directed.process_files()]),
    ]


def run_guest_tests(
    name: str, arguments: Sequence[str], *, preset: str = "gcc", device: str = "fixed_device"
) -> list[Result]:
    """Builds what the tests that boot Linux need, then runs them."""
    built = build_for_guests(preset, sorted({"fixed_device", device}))
    if built[-1].state is not State.PASS:
        return built
    return built + run_in_guests(name, arguments)


def build_for_guests(preset: str, devices: Sequence[str]) -> list[Result]:
    """The device processes and the guest image."""
    return run_steps(
        {
            "device: configure": ["cmake", "--preset", preset],
            "device: build": ["cmake", "--build", "--preset", preset, "--target", *devices],
            "guest image: build": ["tools/guest/build.sh", "build/guest"],
        }
    )


def run_in_guests(name: str, arguments: Sequence[str]) -> list[Result]:
    # A failed test leaves its directory as evidence, a passed one leaves nothing.
    evidence = [f"--basetemp={REPORTS}/{name}", "-o", "tmp_path_retention_policy=failed"]
    return run_pytest(name, [*GUEST_WORKERS, *evidence, *arguments])


def run_gate(_: Sequence[str]) -> list[Result]:
    needs = json.loads(os.environ.get("NICT_NEEDS") or "{}")
    # ci.yml looks for the mark of a full run in `gate` once more, and sets this only then.
    passed = os.environ.get("NICT_PASSED") == "true"
    return job_verdicts(tables.listed_jobs(), needs, tables.code_jobs() if passed else ())


def tidy_job(name: str) -> Job:
    return Job(
        run=lambda _: tidy.run_tidy(name, run_steps),
        tools=("cmake", "ninja", "clang-21", "clang++-21", "clang-tidy-21", "clang-tidy-cache"),
    )


def sanitize_job(run: Callable[[Sequence[str]], list[Result]]) -> Job:
    return Job(run=run, tools=("cmake", "ctest", "ninja", "gcc-15", "g++-15"))


def bounded_job(name: str) -> Job:
    return Job(run=lambda selection: bounded.run_bounded(name, selection), tools=("cbmc",))


JOBS = {
    "lint": Job(
        run=lint.run_lint,
        tools=(
            "clang-format-21",
            "gh-actions-lock",
            "git",
            "mypy",
            "ruff",
            "shellcheck",
            "zizmor",
        ),
    ),
    "selftest": Job(
        run=lambda selection: run_guest_tests("selftest", ["tests/selftest", *selection]),
        tools=(
            "cbmc",
            "cmake",
            "ctest",
            "g++-15",
            "gcc-15",
            "git",
            "ninja",
            "qemu-system-x86_64",
        ),
    ),
    "capability": Job(
        run=lambda selection: run_pytest(
            "capability", ["tests/capability", "-n", "auto", "--dist", "loadfile", *selection]
        ),
        # Each capability test names its own tool. A missing one is caught there.
        tools=(),
    ),
    "gcc": Job(
        run=lambda selection: build_and_test("gcc", selection),
        tools=("cmake", "ctest", "ninja", "gcc-15", "g++-15"),
    ),
    "clang": Job(
        run=lambda selection: build_and_test("clang", selection),
        tools=("cmake", "ctest", "ninja", "clang-21", "clang++-21"),
    ),
    "tidy": tidy_job("tidy"),
    "cbmc": bounded_job("cbmc"),
    "sanitize": sanitize_job(run_sanitize),
    **{part: sanitize_job(partial(run_sanitize_part, part)) for part in sanitize.PARTS},
    "trace": Job(run=trace.run_trace, tools=()),
    # Joins ci/jobs.txt with the firmware. Before that it checks nothing.
    "static": Job(
        run=structure.run_static,
        tools=("cmake", "ninja", "gcc-15", "g++-15", "clang-21", "cppcheck", "readelf"),
    ),
    "rv32": Job(
        run=rv32.run_rv32,
        tools=(
            "cmake",
            "ninja",
            "gcc-15",
            "g++-15",
            "riscv64-unknown-elf-gcc",
            "riscv64-unknown-elf-nm",
            "riscv64-unknown-elf-objcopy",
            "riscv64-unknown-elf-readelf",
        ),
    ),
    # Not jobs of CI: `gcc`, `clang` and `sanitize` run the rows of closed stages.
    "directed": Job(
        run=lambda selection: directed.run_directed(selection, run_ctest, run_process_rows),
        tools=("cmake", "ctest", "ninja", "gcc-15", "g++-15"),
    ),
    "defects": Job(
        run=defects.run_defects,
        tools=("cmake", "ninja", "gcc-15", "g++-15", "clang-21", "cppcheck", "git", "readelf"),
    ),
    # Jobs of the daily run only.
    "random": Job(
        run=lambda selection: random_host.run_random(selection, run_steps),
        tools=("cmake", "ninja", "gcc-15", "g++-15"),
    ),
    "fuzz": Job(
        run=lambda selection: random_host.run_fuzz(selection, run_steps),
        tools=("cmake", "ninja", "clang-21", "clang++-21"),
    ),
    "guest-smoke": Job(
        run=run_guest_smoke,
        tools=("cmake", "ninja", "gcc-15", "g++-15", "qemu-system-x86_64"),
    ),
    "gate": Job(run=run_gate, tools=()),
}

# What closes a stage besides the rows of the witness and detector tables.
STAGE_1_JOBS = (
    "lint",
    "selftest",
    "capability",
    "gcc",
    "clang",
    "tidy",
    "sanitize",
    "static",
    "rv32",
    "trace",
    "guest-smoke",
)
STAGE_JOBS = {
    0: ("lint", "selftest", "capability", "gcc", "clang", "tidy", "sanitize", "guest-smoke"),
    1: STAGE_1_JOBS,
    2: (*STAGE_1_JOBS, "cbmc"),
}


def run_job(name: str, selection: Sequence[str]) -> list[Result]:
    if tidy.PART.fullmatch(name):
        job: Job | None = tidy_job(name)
    elif bounded.PART.fullmatch(name):
        job = bounded_job(name)
    else:
        job = JOBS.get(name)
    if job is None:
        return [Result(test=name, state=State.ERROR, reason="unknown job, or not built yet")]
    missing = [tool for tool in job.tools if shutil.which(tool) is None]
    if missing:
        reason = f"missing tool: {', '.join(missing)}"
        return [Result(test=name, state=State.ERROR, reason=reason)]
    try:
        return job.run(selection)
    except (InfrastructureError, OSError) as error:
        return [Result(test=name, state=State.ERROR, reason=str(error))]


def run_stage(stage: int) -> list[Result]:
    if stage not in STAGE_JOBS:
        return [Result(test=f"stage {stage}", state=State.ERROR, reason="not built yet")]
    core = tables.core_rows(stage)
    print(f"stage {stage}: {len(core)} core rows in the witness and detector tables")
    results = run_core_rows(stage, core)
    if any(result.reason.startswith("NOT_RUN") for result in results):
        # The verdict is certain, so the other jobs would only delay it.
        return results
    for name in STAGE_JOBS[stage]:
        print(f"== {name}", flush=True)
        results += run_job(name, [])
    return results


def run_core_rows(stage: int, core: Sequence[str]) -> list[Result]:
    """Every core row gives at least one result with its name."""
    if not core:
        return []
    witnesses = directed.rows(stage, core_only=True)
    structural = [row for row in core if row.startswith(directed.STRUCTURE)]
    planted = [row for row in core if row in defects.defects_up_to(stage)]
    parts: dict[str, Callable[[], list[Result]]] = {
        "directed": lambda: directed.run_rows(witnesses, run_ctest, run_process_rows),
        "static": lambda: structure.run_static(structural),
        "defects": lambda: defects.run_defects(planted),
    }
    results = []
    for name, run in parts.items():
        try:
            results += run()
        except (InfrastructureError, OSError) as error:
            results.append(Result(test=name, state=State.ERROR, reason=str(error)))
    others = set(core) - {*witnesses, *structural, *planted}
    return results + [
        Result(test=row, state=State.ERROR, reason="NOT_RUN: nothing runs this row yet")
        for row in sorted(others)
    ]


def report(title: str, results: Sequence[Result], seconds: float) -> None:
    counts = {state: sum(result.state is state for result in results) for state in State}
    totals = ", ".join(f"{count} {state}" for state, count in counts.items() if count)
    line = f"{title}: {totals or 'no results'} in {seconds:.0f} s, exit {exit_code(results)}"
    problems = [r for r in results if r.state is not State.PASS]
    for problem in problems:
        print(f"{problem.state} {problem.test}: {problem.reason}")
    notes = [r.note for r in results if r.note]
    if seconds > SLOW_SECONDS and title in tables.listed_jobs():
        slow = f"{title} took more than {SLOW_SECONDS // 60} minutes, see AUT-46"
        notes.append(f"WARNING: {slow}")
        if "GITHUB_ACTIONS" in os.environ:
            print(f"::warning::{slow}")
    for note in notes:
        print(note)
    print(line, flush=True)
    if summary := os.environ.get("NICT_SUMMARY"):
        listed = "".join(f"- {p.state} `{p.test}`: {p.reason}\n" for p in problems)
        listed += "".join(f"- {note}\n" for note in notes)
        Path(summary).write_text(f"**{line}**\n\n{listed}", encoding="utf-8")


def main(arguments: Sequence[str]) -> int:
    started = time.monotonic()
    match arguments:
        case ["stage", number] if number.isdecimal():
            results = run_stage(int(number))
        case [name, *selection] if name != "stage":
            results = run_job(name, selection)
        case _:
            print("usage: ci/run.sh <job> [selection...] | stage <n>", file=sys.stderr)
            return 2
    report(" ".join(arguments), results, time.monotonic() - started)
    return exit_code(results)


if __name__ == "__main__":
    os.chdir(ROOT)
    sys.exit(main(sys.argv[1:]))
