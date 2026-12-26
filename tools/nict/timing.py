"""The computing time of the measured passes: the limits of LOP-04 and STA-02
(CHK-COST), and the page docs/timing.md (docs/automation.md, Computing time)."""

from collections.abc import Mapping, Sequence
from pathlib import Path

from nict import passes
from nict.passes import IDLE, REFUSED, START, Pass
from nict.results import Result, State

PAGE = Path("docs/timing.md")
COPY = Path("build/reports/rv32/timing.md")

# docs/spec/firmware.md, Computing time, in units of 10 ns.
PASS_LIMIT = 10_000
START_LIMIT = 1_000_000

NAMES = {
    IDLE: "Idle pass",
    REFUSED: "Pass after a failed hardware check",
    START: "Start sequence",
}
MINUS = "\u2212"
HEADER = ("Work", "Instructions", "Accesses", "Cost µs", "Limit µs", "Margin µs", "Input")
TEXT = """\
# Computing time

The longest measured pass of each handler, against the [limits of a
pass](spec/firmware.md#computing-time). The job `rv32` writes this page and compares it.
A change of the firmware [copies the new one](automation.md#computing-time).

- The numbers are measurements of the image that the pinned compiler builds from this tree.
- The reference CPU is an assumption. It needs 0.01 µs for an \
instruction and 0.1 µs more for a device access.
- The longest *measured* pass is not a proven worst case.
"""


def limit_of(handler: str) -> int:
    return START_LIMIT if handler == START else PASS_LIMIT


def microseconds(cost: int) -> str:
    """Exact, because the unit of a cost is 10 ns."""
    text = f"{abs(cost) // 100:,}.{abs(cost) % 100:02}"
    return MINUS + text if cost < 0 else text


def over_limit(measured: Sequence[Pass]) -> dict[tuple[str, str], list[Pass]]:
    """The passes over their limit by handler and input, the most expensive first."""
    found: dict[tuple[str, str], list[Pass]] = {}
    for entry in sorted(measured, key=lambda entry: entry.cost, reverse=True):
        if entry.cost > limit_of(entry.handler):
            found.setdefault((entry.handler, entry.input), []).append(entry)
    return found


def problem_of(over: Sequence[Pass]) -> str:
    """What is wrong with these passes of one handler and one input. The reader knows the
    specification and may not know the recordings."""
    top = over[0]
    if top.handler == START:
        rule, place = "STA-02", f"CPU start {top.start}"
    else:
        rule, place = "LOP-04", f"CPU start {top.start}, pass {top.number}"
    work = NAMES.get(top.handler, f"{top.handler} pass")
    return (
        f"CHK-COST | {rule} | {', '.join(filter(None, (work, top.input)))}"
        f" | expected: at most {microseconds(limit_of(top.handler))} µs"
        f" | actual: {microseconds(top.cost)} µs, {top.instructions:,} instructions and "
        f"{top.accesses} accesses | {len(over)} of them, the longest in {top.recording}, {place}"
    )


def limit_results(measured: Sequence[Pass], *, enforced: bool) -> list[Result]:
    """One result for each kind of pass over its limit, or one that says there is none. As
    long as LOP-04 is not in force, its problems are a note. STA-02 always is."""
    results: list[Result] = []
    shown: list[str] = []
    for (handler, _), over in over_limit(measured).items():
        problem = problem_of(over)
        if enforced or handler == START:
            name = f"rv32: computing time {len(results) + 1}"
            results.append(Result(test=name, state=State.FAIL, reason=problem))
        else:
            shown.append(problem)
    if results:
        return results
    note = ""
    if shown:
        lines = "".join(f"\n  - {problem}" for problem in shown)
        note = f"Over the limit, which is in force when NIC_ROTATION is 4:{lines}"
    return [Result(test="rv32: computing time", state=State.PASS, note=note)]


# The page


def row(entry: Pass) -> str:
    limit = limit_of(entry.handler)
    cells = (
        NAMES.get(entry.handler, entry.handler),
        f"{entry.instructions:,}",
        f"{entry.accesses:,}",
        microseconds(entry.cost),
        microseconds(limit),
        microseconds(limit - entry.cost),
        entry.input,
    )
    return f"| {' | '.join(cells)} |"


def page(longest: Mapping[str, Pass]) -> str:
    """The rows have the order of `passes.HANDLERS`."""
    rows = [row(longest[name]) for name in passes.HANDLERS if name in longest]
    table = [f"| {' | '.join(HEADER)} |", "| --- | ---: | ---: | ---: | ---: | ---: | --- |", *rows]
    return TEXT + "\n" + "\n".join(table) + "\n"


def differences(committed: str, measured: str) -> list[str]:
    """Row by row, and then everything else."""
    old, new = _rows(committed), _rows(measured)
    found = [
        f"{name} | {PAGE}: {old.get(name, 'no such row')}"
        f" | measured: {new.get(name, 'no such row')}"
        for name in dict.fromkeys([*new, *old])
        if old.get(name) != new.get(name)
    ]
    if not found and committed != measured:
        found.append("the text or the order of the rows")
    return found


def _rows(text: str) -> dict[str, str]:
    lines = [line.removeprefix("| ") for line in text.splitlines() if line.startswith("| ")]
    rows = {line.split(" | ")[0]: line.removesuffix(" |") for line in lines}
    return {name: line for name, line in rows.items() if name not in (HEADER[0], "---")}


def page_result(measured: Sequence[Pass], committed: Path = PAGE, copy: Path = COPY) -> Result:
    """Writes the page of this run and compares it with the committed one (AUT-44)."""
    test = "rv32: docs/timing.md"
    longest = {name: kinds["cost"] for name, kinds in passes.longest(measured).items()}
    if missing := [name for name in passes.HANDLERS if name not in longest]:
        reason = f"no measurement for {', '.join(missing)}"
        return Result(test=test, state=State.ERROR, reason=reason)
    text = page(longest)
    copy.parent.mkdir(parents=True, exist_ok=True)
    copy.write_text(text, encoding="utf-8")
    old = committed.read_text(encoding="utf-8") if committed.exists() else ""
    if not old:
        reason = f"there is no {committed}. {copy} is the new page"
        return Result(test=test, state=State.FAIL, reason=reason)
    if problems := differences(old, text):
        reason = f"CHK-COST | AUT-44 | {'; '.join(problems)} | {copy} is the new page"
        return Result(test=test, state=State.FAIL, reason=reason)
    return Result(test=test, state=State.PASS)
