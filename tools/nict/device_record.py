"""The device's own record of a run. `registers.jsonl` has one line for each entry of
interface/observation.hpp, which says what the fields mean."""

import json
import re
from dataclasses import dataclass, field
from pathlib import Path

INTERFACE = Path(__file__).resolve().parents[2] / "interface"

# The values of `Observed`, in their order.
KINDS = (
    "cpu_start",
    "pass_begin",
    "pass_end",
    "wait_begin",
    "wait_end",
    "read",
    "write",
    "level",
    "pending",
    "lost",
    "fault",
    "closed",
    "classify_begin",
    "classify_end",
    "config_read",
    "available_index",
    "fetch",
    "dma_begin",
    "dma_end",
    "guest_write",
    "used_element",
    "used_index",
    "available_flags",
    "notify",
    "config_notify",
    "frame_sent",
    "frame_end",
    "discard",
    "refused",
)
# What happens all the time and is shown on demand only.
ROUTINE = frozenset(
    {"pass_begin", "pass_end", "wait_begin", "wait_end", "read", "write", "closed", "config_read"}
)
FIELDS = {"number": int, "time_ns": int, "kind": str, "address": int, "value": int}

# docs/spec/device-interface.md and docs/spec/management.md
START_CAUSES = ("power-on", "watchdog", "software", "panic")
DROP_BASE = 0x100
DROPS = {
    2: "LENGTH",
    3: "LINK",
    4: "MODE",
    5: "VLAN",
    6: "QUEUE",
    7: "NO_BUFFER",
    8: "BUFFER_SIZE",
    9: "DISCARD",
    10: "RING_ERROR",
}
COUNTERS = range(0x500, 0x540, 4)
WINDOWS = {
    "settings": range(0x40001000, 0x40002000),
    "command": range(0x40010000, 0x40011000),
    "request": range(0x40020000, 0x40020100),
    "reply": range(0x40020100, 0x40020200),
    "event ring": range(0x40020200, 0x40020400),
}
TRACE_COUNT = 0x0FFC
TRACE_RECORDS = 0x1000
TRACE_KEPT = 256


def _constants() -> dict[str, int]:
    text = (INTERFACE / "registers.h").read_text(encoding="utf-8")
    return {name: int(value, 0) for name, value in re.findall(r"(\w+) = (0x\w+|\d+),", text)}


CONSTANTS = _constants()
REGISTERS = CONSTANTS["REGISTER_BASE"]
QUEUES = CONSTANTS["REG_QUEUE_BASE"]
STRIDE = CONSTANTS["REG_QUEUE_STRIDE"]
RETAINED = range(
    CONSTANTS["RETAINED_BASE"], CONSTANTS["RETAINED_BASE"] + CONSTANTS["RETAINED_SIZE"]
)
EVENTS = {
    value: name.removeprefix("EVENT_")
    for name, value in CONSTANTS.items()
    if name.startswith("EVENT_") and name != "EVENT_COUNT"
}
_PLACES = {
    name.removeprefix("REG_"): value
    for name, value in CONSTANTS.items()
    if name.startswith("REG_") and not name.startswith(("REG_QUEUE_", "REG_COUNTER_"))
}
QUEUE_REGISTERS = {value: name for name, value in _PLACES.items() if name.startswith("Q_")}
GLOBAL_REGISTERS = {value: name for name, value in _PLACES.items() if not name.startswith("Q_")}
# QUEUE_PENDING has the prefix of the queue constants, but is a register of its own.
GLOBAL_REGISTERS[CONSTANTS["REG_QUEUE_PENDING"]] = "QUEUE_PENDING"
TIME_US = REGISTERS + CONSTANTS["REG_TIME_US"]


@dataclass(frozen=True, slots=True, kw_only=True)
class Entry:
    number: int
    time_ns: int
    kind: str
    address: int
    value: int

    @property
    def time_us(self) -> int:
        """Whole microseconds since the power-on, as TIME_US counts them."""
        return self.time_ns // 1000


@dataclass(frozen=True, slots=True, kw_only=True)
class Commit:
    """What the device saw of a trace record when the count began to include it."""

    words: tuple[int | None, int | None]
    # When the pass read its time, and the value that it got.
    time_us: int
    pass_time: int | None


@dataclass(slots=True)
class DeviceRecord:
    entries: list[Entry] = field(default_factory=list)
    commits: dict[int, Commit] = field(default_factory=dict)
    # TIME_US at the power-on.
    first_time: int = 0
    problems: list[str] = field(default_factory=list)

    @property
    def count(self) -> int:
        return max(self.commits, default=-1) + 1

    def place_of(self, number: int, before: int) -> int:
        """The time of a trace record on the timeline. One that the device did not see comes
        behind its neighbor `before`, or at the end if no later one was seen."""
        if number in self.commits:
            return self.commits[number].time_us
        return before if number < self.count or not self.entries else self.entries[-1].time_us


def name_of(address: int) -> str:
    offset = address - REGISTERS
    if offset in GLOBAL_REGISTERS:
        return GLOBAL_REGISTERS[offset]
    queue, register = divmod(offset - QUEUES, STRIDE)
    # Counters start behind the last of 9 virtqueues.
    if 0 <= queue <= 8 and register in QUEUE_REGISTERS:
        return f"{QUEUE_REGISTERS[register]} of queue {queue}"
    if offset in COUNTERS:
        return f"counter {COUNTERS.index(offset)}"
    if address in RETAINED:
        return f"retained RAM {address - RETAINED.start:#06x}"
    for name, window in WINDOWS.items():
        if address in window:
            return f"{name} {address - window.start:#05x}"
    return f"address {address:#010x}"


def number(value: int) -> str:
    return str(value) if value < 10 else f"{value:#x}"


def describe(entry: Entry) -> str:
    value = entry.value
    match entry.kind:
        case "cpu_start":
            cause = START_CAUSES[value] if value < len(START_CAUSES) else "unknown"
            return f"CPU starts: cause = {cause} ({value})"
        case "level":
            return f"{name_of(entry.address)} becomes {number(value)}"
        case "pending" | "lost":
            bits = [bit for bit in range(32) if value >> bit & 1]
            if entry.address == REGISTERS + CONSTANTS["REG_EV_PENDING"]:
                names = [EVENTS.get(bit, f"bit {bit}") for bit in bits]
                what = f"event {', '.join(names)}"
            else:
                what = f"QUEUE event of queue {', '.join(map(str, bits))}"
            return f"{what} is {'set' if entry.kind == 'pending' else 'LOST'}"
        case "fault":
            return f"FAULT: illegal use of {name_of(entry.address)}"
        case "classify_begin":
            return f"frame {entry.address} arrives, settings generation = {value}"
        case "classify_end" if value >= DROP_BASE:
            reason = DROPS.get(value - DROP_BASE, f"counter {value - DROP_BASE}")
            return f"frame {entry.address} is dropped: {reason}"
        case "classify_end":
            return f"frame {entry.address} goes to queue pair {value}"
        case "config_read":
            return f"host reads configuration {entry.address:#04x}: {value:#010x}"
        case "read" | "write":
            return f"{entry.kind} {name_of(entry.address)} = {number(value)}"
        case _:
            return entry.kind.replace("_", " ")


def read(path: Path) -> DeviceRecord:
    record = DeviceRecord()
    with path.open(encoding="utf-8", errors="replace") as lines:
        for place, line in enumerate(lines):
            try:
                entry = _parse(line, place)
            except ValueError as error:
                # What follows a gap can no longer be trusted.
                record.problems.append(f"{path.name} line {place + 1}: {error}")
                break
            record.entries.append(entry)
    if not record.problems and (not record.entries or record.entries[-1].kind != "closed"):
        record.problems.append(f"{path.name} has no entry `closed` at its end: the run was cut off")
    _follow_trace(record)
    return record


def _parse(line: str, place: int) -> Entry:
    fields = json.loads(line)
    if not isinstance(fields, dict) or {k: type(v) for k, v in fields.items()} != FIELDS:
        raise ValueError(f"not an object with the fields {', '.join(FIELDS)}")
    entry = Entry(**fields)
    if entry.kind not in KINDS:
        raise ValueError(f"the kind {entry.kind} does not exist")
    if entry.number != place:
        raise ValueError(f"the number is {entry.number} and not {place}")
    return entry


def _follow_trace(record: DeviceRecord) -> None:
    """Repeats the writes to the trace, and notes each record when the count includes it."""
    memory: dict[int, int] = {}
    time_read: Entry | None = None
    first = next((e for e in record.entries if e.kind == "read" and e.address == TIME_US), None)
    if first is not None:
        record.first_time = (first.value - first.time_us) % 2**32
    for entry in record.entries:
        if entry.kind in ("cpu_start", "pass_begin"):
            time_read = None
        elif entry.kind == "read" and entry.address == TIME_US and time_read is None:
            time_read = entry
        elif entry.kind == "write" and entry.address in RETAINED:
            offset = entry.address - RETAINED.start
            memory[offset] = entry.value
            if offset != TRACE_COUNT:
                continue
            if entry.value == 0:
                record.commits.clear()
                continue
            index = entry.value - 1
            slot = TRACE_RECORDS + index % TRACE_KEPT * 8
            record.commits[index] = Commit(
                words=(memory.get(slot), memory.get(slot + 4)),
                time_us=(time_read or entry).time_us,
                pass_time=time_read.value if time_read else None,
            )
