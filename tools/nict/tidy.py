"""The job `tidy`: clang-tidy on every file that the preset `tidy` compiles.

CI shares the files among the jobs `tidy-<n>` of ci/jobs.txt, because clang-tidy
takes about ten times as long as the compiler (AUT-45)."""

import hashlib
import json
import re
from collections.abc import Callable, Mapping, Sequence
from pathlib import Path

from nict import tables
from nict.results import InfrastructureError, Result, State

PRESET = "tidy"
BUILD = Path("build") / PRESET
PART = re.compile(r"tidy-\d+")

RunSteps = Callable[[Mapping[str, Sequence[str]]], list[Result]]


def compiled_objects(build: Path) -> list[str]:
    """The objects of a configured build, as its targets name them."""
    commands = json.loads((build / "compile_commands.json").read_text(encoding="utf-8"))
    return sorted(
        str(Path(command["output"]).relative_to(build.absolute())) for command in commands
    )


def part_of(name: str, parts: Sequence[str]) -> str:
    """The one part that checks this object. It depends on the names alone, so a new
    file moves no other one, and a new part takes files but moves none between others."""
    return max(parts, key=lambda part: hashlib.sha256(f"{part} {name}".encode()).digest())


def share(objects: Sequence[str], part: str, jobs: Sequence[str]) -> list[str]:
    """The objects that this part checks, if these are the jobs of CI."""
    parts = [job for job in jobs if PART.fullmatch(job)]
    if part not in parts:
        raise InfrastructureError(f"{part} is not in ci/jobs.txt, so no file belongs to it")
    return [name for name in objects if part_of(name, parts) == part]


def run_tidy(name: str, run_steps: RunSteps) -> list[Result]:
    """`tidy` takes every object, `tidy-<n>` its share."""
    results = run_steps({f"{name}: configure": ["cmake", "--preset", PRESET]})
    if results[-1].state is not State.PASS:
        return results
    every = compiled_objects(BUILD)
    own = share(every, name, tables.listed_jobs()) if PART.fullmatch(name) else every
    if not own:
        raise InfrastructureError(f"{name} has no file to check")
    # CMake runs clang-tidy before it compiles, and stops if clang-tidy reports.
    build = ["cmake", "--build", "--preset", PRESET, "--target", *own]
    return results + run_steps({f"{name}: {len(own)} of {len(every)} files": build})
