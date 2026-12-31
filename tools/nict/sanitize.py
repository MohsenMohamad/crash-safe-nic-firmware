"""The shares of the job `sanitize`, which compiles and tests everything with ASan and UBSan.

CI shares the directories of the build between three jobs, because fewer would take
longer than AUT-46 allows (AUT-49). Each job compiles the libraries that it needs."""

import json
import os
import subprocess
from pathlib import Path

from nict.results import InfrastructureError

PRESET = "sanitize"
ROWS, OTHERS, REHEARSALS = PARTS = ("sanitize-1", "sanitize-2", "sanitize-3")
# The witnesses, and what rehearses them. Their tests take most of the time.
OWN_DIRECTORIES = {ROWS: ("tests/directed",), REHEARSALS: ("tests/rehearsal", "tests/rv32")}


def part_of(directory: Path) -> str:
    """The one job that compiles and tests this directory."""
    for name, own in OWN_DIRECTORIES.items():
        if any(directory.is_relative_to(item) for item in own):
            return name
    return OTHERS


def directories(name: str, build: Path) -> list[str]:
    """The share of this job in a configured build. CMake writes one file with the tests of
    each directory, also if it has none."""
    every = {file.parent.relative_to(build) for file in build.rglob("CTestTestfile.cmake")}
    own = sorted(str(item) for item in every - {Path()} if part_of(item) == name)
    if not own:
        raise InfrastructureError(f"{name} has no directory to test")
    return own


def tests(name: str, build: Path) -> list[str]:
    """The share of this job among the tests. One that runs outside the directories of the
    other two is in `sanitize-2`, so none is left out. A program that was not built counts
    as one test, which fails."""
    command = ["ctest", "--test-dir", str(build), "--show-only=json-v1"]
    listing = subprocess.run(command, capture_output=True, text=True, check=False)
    if listing.returncode != 0:
        raise InfrastructureError(f"CTest cannot list its tests: {listing.stderr.strip()}")
    own = []
    for test in json.loads(listing.stdout)["tests"]:
        values = {entry["name"]: entry["value"] for entry in test["properties"]}
        place = os.path.relpath(values.get("WORKING_DIRECTORY", build), build)
        if part_of(Path(place)) == name:
            own.append(test["name"])
    return own
