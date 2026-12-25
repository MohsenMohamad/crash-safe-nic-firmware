"""The job `trace`: every rule of the specification has one row in trace.csv, and
the row leads to witnesses, checks and defects that exist."""

import csv
import re
from collections import Counter
from collections.abc import Callable, Iterable, Iterator, Mapping, Sequence
from pathlib import Path

from nict import tables
from nict.results import Result, State

# The qualification of a stage raises this number. Up to it, tests must exist.
LAST_CLOSED_STAGE = 0

COLUMNS = ["rule_id", "witness_ids", "check_ids", "defect_ids", "levels"]
# A rule is defined by a list item or by a table row. (L) and the like say where a
# host rule comes from.
RULE = re.compile(r"^(?:\s*- \*\*|\| )([A-Z]{3}-\d{2})(?:\*\*| (?:\([A-Z]+\) )?\|)", re.MULTILINE)
VERIFICATION = Path("docs/verification")


def defined_rules(directory: Path) -> Counter[str]:
    found: Counter[str] = Counter()
    for document in sorted(directory.glob("*.md")):
        found.update(RULE.findall(document.read_text(encoding="utf-8")))
    return found


def read_trace(path: Path) -> tuple[list[str], list[dict[str, str]]]:
    with path.open(encoding="utf-8", newline="") as file:
        reader = csv.DictReader(file)
        return list(reader.fieldnames or []), list(reader)


def column_problems(columns: Sequence[str]) -> Iterator[str]:
    if columns != COLUMNS:
        yield f"the columns are {columns}, not {COLUMNS}"


def rule_problems(rules: Mapping[str, int], rows: Sequence[Mapping[str, str]]) -> Iterator[str]:
    """Every rule is defined once and has one row."""
    if not rules:
        yield "the specification defines no rule"
    for rule, count in rules.items():
        if count != 1:
            yield f"{rule}: defined {count} times"
    listed = Counter(row["rule_id"] for row in rows)
    for rule in sorted(rules.keys() | listed.keys()):
        if rule not in rules:
            yield f"{rule}: in trace.csv, but not in the specification"
        elif listed[rule] != 1:
            yield f"{rule}: {listed[rule]} rows in trace.csv"


def reference_problems(
    rows: Iterable[Mapping[str, str]],
    witnesses: Iterable[str],
    checks: Iterable[str],
    detectors: Mapping[str, str],
) -> Iterator[str]:
    """`detectors` gives the check that must catch each defect."""
    known = {
        "witness_ids": set(witnesses),
        "check_ids": set(checks),
        "defect_ids": set(detectors),
    }
    for row in rows:
        rule = row["rule_id"]
        for column, existing in known.items():
            listed = (row[column] or "").split()
            # Not every rule has a defect of its own, but every family has one.
            if not listed and column != "defect_ids":
                yield f"{rule}: {column} is empty"
            for identifier in listed:
                if identifier not in existing:
                    yield f"{rule}: {identifier} does not exist"
        for defect in (row["defect_ids"] or "").split():
            check = detectors.get(defect)
            if check and check not in (row["check_ids"] or "").split():
                yield f"{rule}: {check} catches {defect}, but check_ids does not name it"


def missing_test_problems(stage: int, directory: Path, root: Path = Path()) -> Iterator[str]:
    """The core rows of the stages up to this one have a test or a patch."""
    sources = [
        path.read_text(encoding="utf-8")
        for pattern in ("tests/**/*.cpp", "tests/**/*.py", "tools/nict/structure.py")
        for path in sorted(root.glob(pattern))
    ]
    text = "\n".join(sources)
    for row in tables.core_rows(stage, directory):
        if row.startswith("W-"):
            names = (row, row.replace("-", "_"))
            if not any(re.search(rf"(?<!\w){name}(?!\d)", text) for name in names):
                yield f"{row}: stage {stage} is closed, but no test names it"
        elif not list(root.glob(f"tests/defects/stage*/{row}.patch")):
            yield f"{row}: stage {stage} is closed, but it has no patch"


def detector_checks(directory: Path = VERIFICATION) -> dict[str, str]:
    """The intended check of every defect."""
    text = (directory / "detectors.md").read_text(encoding="utf-8")
    found = {}
    for row in tables.markdown_rows(text, ("ID", "Set", "Stage")):
        match = re.search(r"CHK-[A-Z]+", row[6])
        found[row[0]] = match[0] if match else ""
    return found


def run_trace(_: Sequence[str]) -> list[Result]:
    columns, rows = read_trace(VERIFICATION / "trace.csv")
    witnesses = (VERIFICATION / "witnesses.md").read_text(encoding="utf-8")
    plan = (VERIFICATION / "plan.md").read_text(encoding="utf-8")
    checks: dict[str, Callable[[], Iterator[str]]] = {
        "columns": lambda: column_problems(columns),
        "rules": lambda: rule_problems(defined_rules(Path("docs/spec")), rows),
        "references": lambda: reference_problems(
            rows,
            [row[0] for row in tables.markdown_rows(witnesses, ("ID", "Set", "Stage"))],
            [row[0] for row in tables.markdown_rows(plan, ("ID", "Checks"))],
            detector_checks(),
        ),
        f"tests of the closed stages, up to {LAST_CLOSED_STAGE}": lambda: missing_test_problems(
            LAST_CLOSED_STAGE, VERIFICATION
        ),
    }
    results = []
    for name, problems_of in checks.items():
        problems = list(problems_of())
        for problem in problems:
            print(f"{name}: {problem}")
        state = State.FAIL if problems else State.PASS
        results.append(Result(test=name, state=state, reason=f"{len(problems)} problems"))
        if problems and name == "columns":
            break
    return results
