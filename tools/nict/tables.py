"""Reads the job list and the tables of the documents."""

import re
from collections.abc import Iterator
from pathlib import Path

from nict.results import InfrastructureError


def listed_jobs(path: Path = Path("ci/jobs.txt")) -> list[str]:
    lines = (line.strip() for line in path.read_text(encoding="utf-8").splitlines())
    jobs = [line for line in lines if line and not line.startswith("#")]
    if not jobs or len(set(jobs)) != len(jobs):
        raise InfrastructureError(f"{path} is empty or names a job twice")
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


def core_rows(stage: int, directory: Path = Path("docs/verification")) -> list[str]:
    """The core witnesses and defects that belong to the gate of a stage."""
    selected = []
    for name in ("witnesses.md", "detectors.md"):
        text = (directory / name).read_text(encoding="utf-8")
        rows = list(markdown_rows(text, ("ID", "Set", "Stage")))
        if not rows:
            raise InfrastructureError(f"{name} has no table with the columns ID, Set, Stage")
        for identifier, kind, first_stage, *_ in rows:
            # Rows of the image update extension have stage X.
            if kind == "C" and first_stage.isdecimal() and int(first_stage) <= stage:
                selected.append(identifier)
    return selected
