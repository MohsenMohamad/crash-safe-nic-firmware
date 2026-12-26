"""What a pass of the firmware did and what it cost, told from its device accesses
(docs/spec/firmware.md, Loop and Computing time)."""

import csv
import json
from collections.abc import Sequence
from dataclasses import asdict, dataclass
from pathlib import Path

from nict.device_record import EVENTS, GLOBAL_REGISTERS, REGISTERS, WINDOWS, Entry
from nict.timeline import CONTROL_COMMANDS

# What the CPU does besides serving an event.
IDLE = "IDLE"
REFUSED = "REFUSED"  # A pass after start step 1 has refused the hardware.
START = "START"
HANDLERS = (*EVENTS.values(), IDLE, REFUSED, START)

UNKNOWN_COMMAND = "unknown command"

ADDRESSES = {name: REGISTERS + offset for offset, name in GLOBAL_REGISTERS.items()}


@dataclass(frozen=True, slots=True, kw_only=True)
class Pass:
    """A whole pass, or a whole start sequence with the number 0."""

    recording: str
    start: int  # Counts the CPU starts of the recording from 1.
    number: int  # Counts the passes of the CPU start from 1.
    handler: str
    instructions: int
    accesses: int
    input: str

    @property
    def cost(self) -> int:
        """In units of 10 ns on the reference CPU."""
        return 10 * self.accesses + self.instructions


class Values:
    """The first value that a pass read from each register, and the first one it wrote."""

    def __init__(self, accesses: Sequence[Entry]) -> None:
        self._first: dict[tuple[str, int], int] = {}
        for access in accesses:
            self._first.setdefault((access.kind, access.address), access.value)

    def read(self, name: str) -> int | None:
        return self._first.get(("read", ADDRESSES[name]))

    def written(self, name: str) -> int | None:
        return self._first.get(("write", ADDRESSES[name]))

    def command(self) -> str | None:
        """The name of the command that the pass copies from the window."""
        code = self._first.get(("read", WINDOWS["command"].start))
        if code is None:
            return None
        return CONTROL_COMMANDS.get((code & 0xFF) << 8 | code >> 8 & 0xFF, UNKNOWN_COMMAND)


def handler_of(values: Values) -> str:
    """The event that a pass serves is the one that it clears."""
    if event := values.written("EV_PENDING"):
        return EVENTS[event.bit_length() - 1]
    if values.written("QUEUE_PENDING") is not None:
        return "QUEUE"
    return REFUSED if values.read("EV_PENDING") is None else IDLE


class Inputs:
    """Says what each pass of a recording had to deal with. It needs the passes in their
    order, because a command that waits goes on in a later one."""

    def __init__(self) -> None:
        self._command = "a command"

    def describe(self, handler: str, values: Values) -> str:
        match handler:
            case "FATAL":
                return f"ERR_STICKY {values.read('ERR_STICKY') or 0:#x}"
            case "HOST":
                return f"HOST_STATE {values.read('HOST_STATE') or 0:#x}"
            case "QUEUE":
                return f"{(values.written('QUEUE_PENDING') or 0).bit_count()} queues"
            case "CTRL":
                return self._execution(values)
            case "TABLE":
                progress = _progress(values)
                return f"{self._command}, {progress}" if progress else "nothing to continue"
            case "TIMER":
                return "no sweep due" if values.read("ERR_STICKY") is None else "sweep"
            case "MBOX":
                return f"MB_STATE {values.read('MB_STATE') or 0:#x}"
            case "LINK":
                return "link up" if values.read("LINK_STATE") else "link down"
            case "START":
                return (
                    "hardware accepted" if values.written("FW_STATE") == 1 else "hardware refused"
                )
            case _:
                return ""

    def _execution(self, values: Values) -> str:
        name = values.command()
        if name is None:
            return "nothing to start"
        state = values.read("CC_STATE") or 0
        size = "longer than the window" if state & 2 else f"{state >> 16} bytes"
        self._command = f"{name}, {size}"
        return f"{self._command}, {_progress(values) or 'waits before BEGIN'}"


def _progress(values: Values) -> str:
    """How far the pass has brought its command. Empty before BEGIN."""
    done = values.written("CC_DONE")
    if done is not None:
        return f"status {done >> 16}"
    return "waits after COMMIT" if values.written("TBL_CTL") else ""


def longest(passes: Sequence[Pass]) -> dict[str, dict[str, Pass]]:
    """For each handler the pass with the highest cost, and the ones with the most
    instructions and accesses. Of equal ones it is the one with more instructions, and
    then the first."""
    found: dict[str, dict[str, Pass]] = {}
    for handler in dict.fromkeys(entry.handler for entry in passes):
        own = [entry for entry in passes if entry.handler == handler]
        found[handler] = {
            "cost": max(own, key=lambda entry: (entry.cost, entry.instructions)),
            "instructions": max(own, key=lambda entry: entry.instructions),
            "accesses": max(own, key=lambda entry: (entry.accesses, entry.instructions)),
        }
    return found


def write_reports(passes: Sequence[Pass], directory: Path) -> None:
    """Every pass in `passes.csv`, and the longest ones in `longest.json`."""
    directory.mkdir(parents=True, exist_ok=True)
    rows = [asdict(entry) | {"cost": entry.cost} for entry in passes]
    with (directory / "passes.csv").open("w", encoding="utf-8", newline="") as file:
        table = csv.DictWriter(file, [*Pass.__slots__, "cost"], lineterminator="\n")
        table.writeheader()
        table.writerows(rows)
    summary = {
        handler: {by: asdict(entry) | {"cost": entry.cost} for by, entry in kinds.items()}
        for handler, kinds in longest(passes).items()
    }
    text = json.dumps(summary, indent=2) + "\n"
    (directory / "longest.json").write_text(text, encoding="utf-8")
