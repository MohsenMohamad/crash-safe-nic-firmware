"""The job rv32: builds the RV32 image, measures it and compares the result with
the limits of docs/plan.md and with firmware/rv32/baseline.toml (AUT-44). Then it runs
the image, see rv32_runs.py."""

import re
import subprocess
import tomllib
from collections.abc import Iterator, Mapping, Sequence
from dataclasses import asdict, dataclass
from pathlib import Path

from nict import rv32_runs
from nict.results import InfrastructureError, Result, State

SOURCE = Path("firmware/rv32")
BUILD = Path("build/rv32")
READELF = "riscv64-unknown-elf-readelf"

# docs/plan.md, "Limits of the RV32 image". The compiler checks the frames, and the
# linker checks the RAM.
CODE_LIMIT = 65_472
STACK_LIMIT = 4_096
# AUT-44.
GROWTH_LIMIT = 0.02

# start.S sets the stack pointer and jumps here. It uses no stack itself.
ENTRY = "run"

NODE = re.compile(r'^node: \{ title: "([^"]+)" label: "([^"]*)"', re.MULTILINE)
EDGE = re.compile(r'^edge: \{ sourcename: "([^"]+)" targetname: "([^"]+)"', re.MULTILINE)
FRAME = re.compile(r"\\n(\d+) bytes \(static\)$")
SEGMENT = re.compile(r"^\s*LOAD(?:\s+0x[0-9a-f]+){3}\s+0x([0-9a-f]+)\s", re.MULTILINE)
STATE_SECTION = re.compile(r"\s\.bss\s+NOBITS\s+[0-9a-f]+\s+[0-9a-f]+\s+([0-9a-f]+)\s")

# What the build or the measurement says about the sample of each limit.
SAMPLES = {
    "frame": r"stack usage is \d+ bytes \[-Werror=stack-usage=\]",
    "ram": r"region `RAM' overflowed",
    "data": r"initialized data: the state belongs into firmware_start",
    "size": r"code of [\d,]+ bytes, limit 65,472",
    "depth": r"stack of [\d,]+ bytes, limit 4,096",
    "cycle": r"stack depth unknown: cycle through (even|odd)",
    "indirect": r"stack depth unknown: no frame size for __indirect_call",
    "unknown": r"stack depth unknown: no frame size for __udivdi3",
}


class UnknownDepthError(Exception):
    """The call graph does not give the largest stack depth."""


@dataclass(frozen=True, slots=True, kw_only=True)
class CallGraph:
    frames: Mapping[str, int]  # Without the functions whose frame size is not known.
    calls: Mapping[str, frozenset[str]]


@dataclass(frozen=True, slots=True, kw_only=True)
class Size:
    """What baseline.toml records, in bytes."""

    code: int
    state: int
    stack: int


@dataclass(frozen=True, slots=True, kw_only=True)
class Measurement:
    size: Size
    largest_frame: tuple[int, str]
    deepest_path: tuple[str, ...]

    def __str__(self) -> str:
        frame, function = self.largest_frame
        return (
            f"code {self.size.code:,}, state {self.size.state:,}, stack {self.size.stack:,}, "
            f"largest frame {frame:,} bytes in {function}. "
            f"Deepest path: {' > '.join(self.deepest_path)}"
        )


def read_call_graph(texts: Sequence[str]) -> CallGraph:
    """Joins what `-fcallgraph-info=su` wrote for each source file."""
    frames: dict[str, int] = {}
    calls: dict[str, set[str]] = {}
    for text in texts:
        for title, label in NODE.findall(text):
            if frame := FRAME.search(label):
                frames[title] = int(frame[1])
        for source, target in EDGE.findall(text):
            calls.setdefault(source, set()).add(target)
    return CallGraph(
        frames=frames, calls={source: frozenset(targets) for source, targets in calls.items()}
    )


def deepest_path(
    graph: CallGraph, function: str = ENTRY, callers: tuple[str, ...] = ()
) -> tuple[int, tuple[str, ...]]:
    """The largest sum of frames from this function on, and the calls that need it."""
    name = _short(function)
    if function in callers:
        raise UnknownDepthError(f"cycle through {name}")
    if function not in graph.frames:
        raise UnknownDepthError(f"no frame size for {name}")
    inner = [
        deepest_path(graph, callee, (*callers, function))
        for callee in sorted(graph.calls.get(function, ()))
    ]
    depth, path = max(inner, default=(0, ()), key=lambda found: found[0])
    return graph.frames[function] + depth, (name, *path)


def limit_problems(size: Size) -> Iterator[str]:
    if size.code > CODE_LIMIT:
        yield f"code of {size.code:,} bytes, limit {CODE_LIMIT:,}"
    if size.stack > STACK_LIMIT:
        yield f"stack of {size.stack:,} bytes, limit {STACK_LIMIT:,}"


def growth_problems(size: Size, baseline: Size) -> Iterator[str]:
    recorded = asdict(baseline)
    for name, value in asdict(size).items():
        if value > recorded[name] * (1 + GROWTH_LIMIT):
            yield f"{name} grew from {recorded[name]:,} to {value:,} bytes"


def run_rv32(selection: Sequence[str]) -> list[Result]:
    """The whole job, or the image on the named recordings only."""
    configured = _run(["cmake", "-G", "Ninja", "-S", str(SOURCE), "-B", str(BUILD)])
    if configured.returncode != 0:
        print(configured.stdout)
        return [_verdict("rv32: configure", ["CMake failed"])]
    built = _build("firmware_image")
    if built.returncode != 0:
        print(built.stdout)
        return [_verdict("rv32: build", ["the image does not build"])]
    if selection:
        return rv32_runs.run(selection)
    return [*_check_limits(), *rv32_runs.run([])]


def _check_limits() -> list[Result]:
    try:
        measured = _measure("firmware_image", ["firmware", "rv32"])
    except UnknownDepthError as error:
        return [_verdict("rv32: limits", [f"stack depth unknown: {error}"])]
    size = measured.size
    baseline = Size(**tomllib.loads((SOURCE / "baseline.toml").read_text(encoding="utf-8")))
    # The same image against a baseline that it exceeds by more than the limit.
    smaller = Size(**{name: int(value / 1.03) for name, value in asdict(size).items()})
    grown = len(list(growth_problems(size, smaller))) == len(asdict(size))
    return [
        _verdict("rv32: limits", list(limit_problems(size)), note=str(measured)),
        _verdict("rv32: growth", list(growth_problems(size, baseline))),
        _verdict("rv32: sample growth", [] if grown else ["growth of 3% is not reported"]),
        *(_check_sample(name, expected) for name, expected in SAMPLES.items()),
    ]


def _check_sample(name: str, expected: str) -> Result:
    """The sample must fail, and for the reason of its limit."""
    target = f"sample_{name}"
    built = _build(target)
    if built.returncode != 0:
        said = built.stdout
    else:
        try:
            said = "\n".join(limit_problems(_measure(target, [target, "rv32"]).size))
        except UnknownDepthError as error:
            said = f"stack depth unknown: {error}"
    if re.search(expected, said):
        return _verdict(f"rv32: sample {name}", [])
    print(said)
    return _verdict(f"rv32: sample {name}", ["does not fail for its limit"])


def _measure(image: str, targets: Sequence[str]) -> Measurement:
    """Measures an image that is linked from the objects of these CMake targets."""
    elf = str(BUILD / f"{image}.elf")
    segments = SEGMENT.findall(_run([READELF, "--wide", "--segments", elf]).stdout)
    state = STATE_SECTION.search(_run([READELF, "--wide", "--sections", elf]).stdout)
    graphs = [
        file.read_text(encoding="utf-8")
        for target in targets
        for file in sorted(BUILD.glob(f"**/{target}.dir/**/*.ci"))
    ]
    if not segments or not graphs:
        raise InfrastructureError(f"{elf} has no segments or no call graph")
    graph = read_call_graph(graphs)
    depth, path = deepest_path(graph)
    size = Size(
        code=sum(int(size, 16) for size in segments),
        state=int(state[1], 16) if state else 0,
        stack=depth,
    )
    frame, function = max((frame, title) for title, frame in graph.frames.items())
    return Measurement(size=size, largest_frame=(frame, _short(function)), deepest_path=path)


def _short(title: str) -> str:
    """The title of a static function begins with its file."""
    return title.rsplit(":", 1)[-1]


def _verdict(test: str, problems: Sequence[str], note: str = "") -> Result:
    state = State.FAIL if problems else State.PASS
    return Result(test=test, state=state, reason=", ".join(problems), note=note)


def _build(target: str) -> subprocess.CompletedProcess[str]:
    return _run(["cmake", "--build", str(BUILD), "--target", target])


def _run(command: Sequence[str]) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, check=False
    )
