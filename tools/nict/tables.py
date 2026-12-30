"""Reads the job list and the tables of the documents."""

import re
from collections.abc import Iterator
from pathlib import Path

from nict.results import InfrastructureError

JOBS = Path("ci/jobs.txt")


def listed_jobs(path: Path = JOBS) -> list[str]:
    return [job for job, _ in _job_lines(path)]


def code_jobs(path: Path = JOBS) -> list[str]:
    """The jobs that a pull request skips if the same code has passed before (AUT-50)."""
    return [job for job, mark in _job_lines(path) if mark]


def _job_lines(path: Path) -> list[tuple[str, str]]:
    """Each job with its mark."""
    lines = (line.strip() for line in path.read_text(encoding="utf-8").splitlines())
    jobs = [line.partition(" ")[::2] for line in lines if line and not line.startswith("#")]
    if not jobs or len({job for job, _ in jobs}) != len(jobs):
        raise InfrastructureError(f"{path} is empty or names a job twice")
    if unknown := {mark for _, mark in jobs} - {"", "code"}:
        raise InfrastructureError(f"{path} has unknown marks: {', '.join(sorted(unknown))}")
    return jobs


def markdown_rows(text: str, first_columns: tuple[str, ...]) -> Iterator[list[str]]:
    """The data rows of every table whose header starts with these columns."""
    inside = False
    for line in text.splitlines():
        if not line.startswith("|"):
            inside = False
            continue
        cells = [cell.strip() for cell in re.split(r"(?<!\\)\|", line)[1:-1]]
        if tuple(cells[: len(first_columns)]) == first_columns:
            inside = True
        elif inside and not all(re.fullmatch(r":?-+:?", cell) for cell in cells):
            yield cells


def rows(
    stage: int, name: str, *, core_only: bool, directory: Path = Path("docs/verification")
) -> list[str]:
    """The rows of this table that run up to this stage."""
    text = (directory / name).read_text(encoding="utf-8")
    listed = list(markdown_rows(text, ("ID", "Set", "Stage")))
    if not listed:
        raise InfrastructureError(f"{name} has no table with the columns ID, Set, Stage")
    # Rows of the image update extension have stage X.
    return [
        identifier
        for identifier, kind, first_stage, *_ in listed
        if (kind == "C" or not core_only) and first_stage.isdecimal() and int(first_stage) <= stage
    ]


def core_rows(stage: int, directory: Path = Path("docs/verification")) -> list[str]:
    """The core witnesses and defects that belong to the gate of a stage."""
    return [
        row
        for name in ("witnesses.md", "detectors.md")
        for row in rows(stage, name, core_only=True, directory=directory)
    ]
