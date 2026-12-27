"""The job `tidy`: clang-tidy on every file that the preset `tidy` compiles.

CI shares the files among the jobs `tidy-<n>` of ci/jobs.txt, because clang-tidy
takes about ten times as long as the compiler (AUT-45). There ctcache leaves out the
files that passed before and have not changed (AUT-47)."""

import hashlib
import json
import os
import re
import time
from collections.abc import Callable, Mapping, Sequence
from dataclasses import replace
from pathlib import Path

from nict import tables
from nict.results import InfrastructureError, Result, State

PRESET = "tidy"
BUILD = Path("build") / PRESET
PART = re.compile(r"tidy-\d+")
# Any number deals the files. With this one, six parts took about equally long when all
# files were timed on 2026-12-27. Another number deals every file again.
DEAL = {"tidy": 522}
# Without the first two, a removed NOLINT comment is not noticed.
CTCACHE = {
    "CTCACHE_KEEP_COMMENTS": "1",
    "CTCACHE_HASH_INCLUDED_FILES": "1",
    "CTCACHE_NO_LOCAL_STATS": "1",
}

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

    def rank(part: str) -> bytes:
        deal = DEAL.get(part.rpartition("-")[0])
        key = f"{part} {name}" if deal is None else f"{deal} {part} {name}"
        return hashlib.sha256(key.encode()).digest()

    return max(parts, key=rank)


def share(objects: Sequence[str], part: str, jobs: Sequence[str]) -> list[str]:
    """The objects that this part checks, if these are the jobs of CI. The parts of one
    job have the same name in front of their number."""
    kind = re.compile(rf"{re.escape(part.rpartition('-')[0])}-\d+")
    parts = [job for job in jobs if kind.fullmatch(job)]
    if part not in parts:
        raise InfrastructureError(f"{part} is not in ci/jobs.txt, so nothing belongs to it")
    return [name for name in objects if part_of(name, parts) == part]


def run_tidy(name: str, run_steps: RunSteps) -> list[Result]:
    """`tidy` checks every object, `tidy-<n>` what changed in its share."""
    results = run_steps({f"{name}: configure": ["cmake", "--preset", PRESET]})
    if results[-1].state is not State.PASS:
        return results
    every = compiled_objects(BUILD)
    own = share(every, name, tables.listed_jobs()) if PART.fullmatch(name) else every
    if not own:
        raise InfrastructureError(f"{name} has no file to check")
    # Ninja would keep an object after a change of the rules alone.
    for item in own:
        (BUILD / item).unlink(missing_ok=True)
    title = f"{name}: {len(own)} of {len(every)} files"
    if name == PRESET:
        return results + run_steps({title: build_command(own, {"CTCACHE_DISABLE": "1"})})
    # ctcache does not notice another clang-tidy, but ci/run.sh gives each image a
    # directory of its own.
    if "NICT_CACHE" not in os.environ:
        raise InfrastructureError("NICT_CACHE does not name the cache of this image")
    cache = Path(os.environ["NICT_CACHE"]) / "ctcache"
    before = {path.name for path in entries(cache)}
    started = time.time()
    settings = {**CTCACHE, "CTCACHE_DIR": str(cache)}
    [result] = run_steps({title: build_command(own, settings)})
    if result.state is not State.PASS:
        return [*results, result]
    # ctcache gives an entry that it uses a new date.
    used = {path.name for path in entries(cache) if path.stat().st_mtime > started - 1}
    for path in entries(cache):
        if path.name not in used:
            path.unlink()
    note = f"{title}, {len(before & used)} of them unchanged since they passed"
    return [*results, replace(result, note=note)]


def build_command(objects: Sequence[str], settings: Mapping[str, str]) -> list[str]:
    """CMake runs clang-tidy before it compiles, and stops if clang-tidy reports."""
    variables = [f"{name}={value}" for name, value in settings.items()]
    return ["env", *variables, "cmake", "--build", "--preset", PRESET, "--target", *objects]


def entries(cache: Path) -> list[Path]:
    return [path for path in cache.rglob("*") if path.is_file()]
