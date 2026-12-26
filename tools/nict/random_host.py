"""The random host in the jobs: a set of seeds after the tests of a build, and the
fuzzer (docs/verification/plan.md, Random host). Its program judges every seed and
counts the bins. Here each seed becomes one result."""

import re
import subprocess
from collections.abc import Callable, Mapping, Sequence
from pathlib import Path

from nict.results import Result, State

RunSteps = Callable[[Mapping[str, Sequence[str]]], list[Result]]

PROGRAM = Path("host/random/random_host")
REPORTS = Path("build/reports")
LINE = re.compile(
    r"^(?P<state>PASS|FAIL|ERROR) (?P<seed>seed \d+ \w+(?: again)?): .*$(?:\n  (?P<reason>.+)$)?",
    re.MULTILINE,
)
VERDICT = re.compile(r"^result: (PASS|FAIL|ERROR)$", re.MULTILINE)
CODES = {"PASS": 0, "FAIL": 1, "ERROR": 2}

FUZZ_BUILD = Path("build/fuzz")
FUZZ_SECONDS = 600


def results_of(name: str, code: int, output: str) -> list[Result]:
    """One result for each seed, and one for the counts and the end of the program."""
    seeds = [
        Result(
            test=f"{name}: {line['seed']}",
            state=State(line["state"]),
            reason="" if line["state"] == "PASS" else line["reason"] or "",
        )
        for line in LINE.finditer(output)
    ]
    verdicts = VERDICT.findall(output)
    whole = f"{name}: whole set"
    if len(verdicts) != 1 or CODES[verdicts[0]] != code or not seeds:
        reason = f"the random host ended with code {code} and without a complete report"
        return [*seeds, Result(test=whole, state=State.ERROR, reason=reason)]
    missing = re.findall(r"^  (missing .+)$", output, re.MULTILINE)
    reason = "" if code == 0 else "; ".join(missing) or "see the seeds"
    return [*seeds, Result(test=whole, state=State(verdicts[0]), reason=reason)]


def run_set(name: str, build: Path) -> list[Result]:
    """Runs a set of the plan in both profiles. Failures leave their replay files."""
    files = ["--output", str(REPORTS / f"random-{name}")]
    done = subprocess.run(
        [build / PROGRAM, "run", "--set", name, *files],
        stdout=subprocess.PIPE,
        text=True,
        check=False,
    )
    print(done.stdout, flush=True)
    return results_of(f"random {name}", done.returncode, done.stdout)


def run_random(selection: Sequence[str], run_steps: RunSteps) -> list[Result]:
    """The set that a pull request has no time for, or the named sets."""
    target = ["--target", "random_host"]
    results = run_steps(
        {
            "random: configure": ["cmake", "--preset", "gcc"],
            "random: build": ["cmake", "--build", "--preset", "gcc", *target],
        }
    )
    if results[-1].state is State.PASS:
        for name in selection or ["qualification"]:
            results += run_set(name, Path("build/gcc"))
    return results


def run_fuzz(selection: Sequence[str], run_steps: RunSteps) -> list[Result]:
    """libFuzzer on sequences of commands, for some minutes or the given seconds."""
    seconds = int(selection[0]) if selection else FUZZ_SECONDS
    corpus = FUZZ_BUILD / "corpus"
    corpus.mkdir(parents=True, exist_ok=True)
    configure = ["cmake", "--preset", "clang", "-B", str(FUZZ_BUILD), "-D", "RANDOM_FUZZER=ON"]
    limits = ["-max_len=512", f"-max_total_time={seconds}", f"-artifact_prefix={REPORTS}/"]
    REPORTS.mkdir(parents=True, exist_ok=True)
    return run_steps(
        {
            "fuzz: configure": configure,
            "fuzz: build": ["cmake", "--build", str(FUZZ_BUILD), "--target", "fuzz_commands"],
            "fuzz: commands": [
                str(FUZZ_BUILD / "host/random/fuzz_commands"),
                *limits,
                str(corpus),
            ],
        }
    )
