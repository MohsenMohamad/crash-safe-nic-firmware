"""Result states, and the verdict of a job (AUT-02 to AUT-04, AUT-30 to AUT-32)."""

import re
from collections.abc import Collection, Iterable, Mapping
from dataclasses import dataclass
from enum import StrEnum
from pathlib import Path
from xml.etree import ElementTree

# A test that lost its guest or a tool records this property. JUnit XML has no
# other way to tell it from a failed check.
STATE_PROPERTY = "nict_state"

# What tests/directed prints: a run without a verdict, and the first failed check.
NO_VERDICT = re.compile(r"^NICT_STATE ERROR (.*)$", re.MULTILINE)
FAILED_CHECK = re.compile(r"^(?:CHECK |TRIGGER missing).*$", re.MULTILINE)


class State(StrEnum):
    PASS = "PASS"
    FAIL = "FAIL"
    ERROR = "ERROR"
    SKIP = "SKIP"


@dataclass(frozen=True, slots=True, kw_only=True)
class Result:
    test: str
    state: State
    reason: str = ""
    # A measurement for the job page, whatever the state.
    note: str = ""


class InfrastructureError(Exception):
    """Something outside the tested product failed, so there is no verdict."""


def exit_code(results: Iterable[Result]) -> int:
    """0 all passed, 1 a test failed, 2 no verdict. The higher code wins."""
    states = [result.state for result in results]
    if not states or State.ERROR in states or State.SKIP in states:
        return 2
    return 1 if State.FAIL in states else 0


def compare_with_selection(selected: Iterable[str], results: Iterable[Result]) -> list[Result]:
    """Adds an ERROR for every selected test without exactly one result, and for
    every result that nobody selected."""
    checked = list(results)
    selection = list(selected)
    counts: dict[str, int] = {}
    for result in checked:
        counts[result.test] = counts.get(result.test, 0) + 1
    for test in selection:
        if counts.get(test, 0) != 1:
            reason = f"selected, but has {counts.get(test, 0)} results"
            checked.append(Result(test=test, state=State.ERROR, reason=reason))
    for test in counts.keys() - set(selection):
        checked.append(Result(test=test, state=State.ERROR, reason="ran without being selected"))
    if not selection:
        checked.append(Result(test="selection", state=State.ERROR, reason="no test is selected"))
    return checked


def read_junit(path: Path, *, classname: bool) -> list[Result]:
    """Reads the report of CTest or pytest. pytest needs the class name to make
    a test name unique."""
    try:
        root = ElementTree.parse(path).getroot()
    except (OSError, ElementTree.ParseError) as error:
        raise InfrastructureError(f"no readable report {path}: {error}") from error
    results = []
    for case in root.iter("testcase"):
        name = case.get("name", "")
        test = f"{case.get('classname', '')}::{name}" if classname else name
        state, reason = _state_of(case)
        results.append(Result(test=test, state=state, reason=reason))
    return results


def _state_of(case: ElementTree.Element) -> tuple[State, str]:
    properties = {p.get("name"): p.get("value", "") for p in case.iter("property")}
    recorded = properties.get(STATE_PROPERTY)
    # CTest marks what it did not run in the status only.
    if case.get("status") in ("notrun", "disabled"):
        return State.ERROR, "not run"
    # A test program has no exit code for this either.
    output = case.findtext("system-out") or ""
    if case.find("failure") is not None:
        if lost := NO_VERDICT.search(output):
            return State.ERROR, lost[1]
        if first := FAILED_CHECK.search(output):
            return State.FAIL, first[0]
    for tag, state in (("error", State.ERROR), ("failure", State.FAIL), ("skipped", State.SKIP)):
        found = case.find(tag)
        if found is not None:
            text = found.get("message") or found.text or ""
            first_line = text.strip().splitlines()[0] if text.strip() else ""
            return State(recorded) if recorded else state, first_line
    return State.PASS, ""


def pytest_id(node_id: str) -> str:
    """Turns a pytest node ID into the name that its JUnit report uses."""
    path, _, rest = node_id.partition("::")
    base, bracket, parameters = rest.partition("[")
    *classes, name = base.split("::")
    module = path.removesuffix(".py").replace("/", ".")
    return f"{'.'.join([module, *classes])}::{name}{bracket}{parameters}"


def job_verdicts(
    jobs: Iterable[str],
    needs: Mapping[str, Mapping[str, object]],
    may_skip: Collection[str] = (),
) -> list[Result]:
    """The `gate` rule (AUT-40): every listed job must have succeeded. `may_skip` names those
    that passed before with the same code (AUT-50)."""
    results = []
    for job in jobs:
        outcome = str(needs[job].get("result", "")) if job in needs else "missing"
        match outcome:
            case "success":
                results.append(Result(test=job, state=State.PASS))
            case "skipped" if job in may_skip:
                note = f"{job}: skipped, the same code has passed before"
                results.append(Result(test=job, state=State.PASS, note=note))
            case "failure":
                results.append(Result(test=job, state=State.FAIL, reason=outcome))
            case _:
                results.append(Result(test=job, state=State.ERROR, reason=outcome or "no result"))
    return results
