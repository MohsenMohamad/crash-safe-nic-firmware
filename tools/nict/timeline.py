"""`nict trace`: the trace that the firmware keeps in retained RAM, as a timeline. The
format is that of docs/spec/firmware.md, Trace and panic record. Nothing here is taken
from the firmware, so that a mistake there shows."""

import argparse
import struct
from collections.abc import Sequence
from dataclasses import dataclass, field
from pathlib import Path

from nict import device_record
from nict.device_record import EVENTS, START_CAUSES, DeviceRecord

# docs/spec/management.md, Retained RAM layout
IMAGE_SIZE = 0x2000
HEADER = 0x0FF8
RECORDS = 0x1000
KEPT = 256
MAGIC = 0x54524143

DEVICE_FILE = "registers.jsonl"

NO_QUEUE = 0xFF
QUEUE_COUNT = 9
TRACED_EVENTS = {bit: EVENTS[bit] for bit in (0, 1, 7)}
QUEUE_COMMANDS = {1: "START", 2: "STOP", 3: "ABORT", 4: "RESUME", 5: "RELEASE", 6: "FORCE"}
# docs/spec/host-interface.md, Control commands
CONTROL_COMMANDS = {
    0x0000: "PROMISC",
    0x0001: "ALLMULTI",
    0x0100: "MAC_TABLE_SET",
    0x0101: "MAC_ADDR_SET",
    0x0200: "VLAN_ADD",
    0x0201: "VLAN_DEL",
    0x0400: "VQ_PAIRS_SET",
    0x0401: "RSS_CONFIG",
    0x0600: "COAL_TX_SET",
    0x0601: "COAL_RX_SET",
}
# docs/spec/management.md. Event 1, START, is no fault.
FAULTS = {
    2: "CONFIG_LOST",
    3: "FEATURES",
    4: "QUEUE_ERROR",
    5: "DMA_STUCK",
    6: "LOST_EVENT",
    7: "MISUSE",
    8: "ABNORMAL_START",
    9: "FAILED",
}
OPCODES = {
    0x01: "HELLO",
    0x10: "QOS_SET",
    0x11: "QOS_GET",
    0x20: "STATS_GET",
    0x21: "HEALTH_GET",
    0x22: "QUEUE_GET",
    0x23: "LOG_READ",
    0x40: "RESTART",
}
STATUSES = (
    "OK",
    "E_LEN",
    "E_CRC",
    "E_PROTO",
    "E_OPCODE",
    "E_SEQ",
    "E_STATE",
    "E_ARG",
    "E_BUSY",
    "E_IMAGE",
    "E_COMPAT",
)


class DamageError(ValueError):
    """This is not a good record. Its bytes are shown, and not what they might mean."""

    word = "DAMAGED"


class DoubtError(DamageError):
    """There are two readings, and nothing here decides between them."""

    word = "IN DOUBT"


@dataclass(frozen=True, slots=True)
class Record:
    number: int
    raw: bytes

    @property
    def offset(self) -> int:
        return RECORDS + self.number % KEPT * 8

    @property
    def time(self) -> int:
        """TIME_US, so modulo 2^32."""
        return int.from_bytes(self.raw[:4], "little")

    @property
    def place(self) -> str:
        return f"record {self.number} at {self.offset:#06x}"


@dataclass(slots=True)
class Trace:
    count: int = 0
    records: list[Record] = field(default_factory=list)
    problems: list[str] = field(default_factory=list)


@dataclass(frozen=True, slots=True, kw_only=True)
class Line:
    # The order on the timeline. A line without a place of its own keeps the one before.
    time_us: int
    time: str = ""
    number: str = ""
    firmware: str = ""
    device: str = ""


def read_image(data: bytes) -> Trace:
    trace = Trace()
    if len(data) != IMAGE_SIZE:
        kind = "short" if len(data) < IMAGE_SIZE else "long"
        trace.problems.append(f"the image is too {kind}: {len(data)} bytes instead of {IMAGE_SIZE}")
    if len(data) < RECORDS:
        trace.problems.append(f"the trace header at {HEADER:#06x} is missing")
        return trace
    magic, count = struct.unpack_from("<II", data, HEADER)
    if magic != MAGIC:
        trace.problems.append(
            f"no trace: the magic at {HEADER:#06x} is {magic:#010x} instead of {MAGIC:#010x}"
        )
        return trace
    trace.count = count
    for number in range(max(0, count - KEPT), count):
        offset = RECORDS + number % KEPT * 8
        if len(raw := data[offset : offset + 8]) == 8:
            trace.records.append(Record(number, raw))
    if missing := min(count, KEPT) - len(trace.records):
        trace.problems.append(f"{missing} records are missing behind {len(data) // 8 * 8:#06x}")
    return trace


def _known(names: dict[int, str], what: str, value: int) -> str:
    if value not in names:
        raise DamageError(f"{what} {value} does not exist")
    return f"{what} = {names[value]} ({value})"


def describe(raw: bytes) -> str:
    """What the record says. Raises DamageError for anything that the table does not list."""
    _, code, queue, argument = struct.unpack("<IBBH", raw)
    high, low = divmod(argument, 256)
    match code:
        case 1:
            text = "CPU start: " + _known(dict(enumerate(START_CAUSES)), "cause", argument)
        case 2:
            text = "event served: " + _known(TRACED_EVENTS, "event", argument)
        case 3:
            text = "queue command: " + _known(QUEUE_COMMANDS, "command", argument)
        case 4:
            # The host may send any number.
            name = CONTROL_COMMANDS.get(argument, "unknown")
            text = f"control command: class = {high}, command = {low} ({name})"
        case 5:
            text = "command completed: " + _known({0: "OK", 1: "ERR"}, "status", argument)
        case 6 if argument == 0:
            text = "reset done"
        case 6:
            raise DamageError(f"the argument is {argument} instead of 0")
        case 7:
            text = f"record commit: generation = {argument} (16 of its 32 bits)"
        case 8:
            text = f"rate changed: rate = {argument} Mbit/s"
        case 9:
            text = "fault: " + _known(FAULTS, "type", argument)
        case 10:
            opcode = f"opcode = {OPCODES.get(high, 'unknown')} ({high:#04x})"
            status = _known(dict(enumerate(STATUSES)), "status", low)
            text = f"mailbox request: {opcode}, {status}"
        case _:
            raise DamageError(f"code {code} does not exist")
    return text + _queue(code, queue)


def _queue(code: int, queue: int) -> str:
    # Only TX queues have a rate, and they are the odd ones below the control queue.
    allowed = range(1, QUEUE_COUNT, 2) if code == 8 else range(QUEUE_COUNT)
    if code in (3, 8, 9) and queue in allowed:
        return f", queue = {queue}"
    if queue == NO_QUEUE and code not in (3, 8):
        return ""
    raise DamageError(f"queue {queue:#04x} is not possible with code {code}")


def _doubt(records: Sequence[Record], count: int) -> str:
    """A full trace writes the next record over the oldest one. If the CPU stopped there,
    the oldest one is lost, and its time is mostly later than the next one."""
    if count < KEPT or len(records) < 2 or records[0].number != count - KEPT:
        return ""
    if (records[1].time - records[0].time) % 2**32 < 2**31:
        return ""
    return (
        "its time is later than that of the next record. Either more than 2^31 us lie between "
        "the two, or the CPU stopped while it wrote a new record over this one"
    )


def _against_device(record: Record, device: DeviceRecord) -> str:
    """Why this is not the record that the device saw, if it is not."""
    commit = device.commits.get(record.number)
    if commit is None:
        # A device record that was cut off does not reach this far.
        return "" if device.problems else "the device saw no such record"
    if struct.unpack("<II", record.raw) != commit.words:
        seen = " ".join("nothing" if w is None else f"{w:#010x}" for w in commit.words)
        return f"the device saw {seen} there"
    if commit.pass_time != record.time:
        return f"its time is {record.time}, but its pass read {commit.pass_time}"
    return ""


def _text(record: Record, device: DeviceRecord | None, doubt: str) -> str:
    text = describe(record.raw)
    if device and (problem := _against_device(record, device)):
        raise DamageError(problem)
    if doubt and not (device and record.number in device.commits):
        raise DoubtError(doubt)
    return text


def firmware_lines(trace: Trace, device: DeviceRecord | None) -> list[Line]:
    """One line for each record. Damaged ones add their problem to the trace."""
    lines: list[Line] = []
    place = 0
    before: Record | None = None
    doubt = _doubt(trace.records, trace.count)
    for record in trace.records:
        if device:
            place = device.place_of(record.number, place)
        try:
            text = _text(record, device, doubt)
        except DamageError as error:
            trace.problems.append(f"{record.place}: {error}")
            lines.append(
                Line(
                    time_us=place,
                    number=str(record.number),
                    firmware=f"{error.word}: {record.raw.hex(' ')}",
                )
            )
        else:
            if before is not None and record.time < before.time:
                lines.append(Line(time_us=place, firmware="-- TIME_US wrapped to 0 --"))
            time = _seconds(record.time)
            lines.append(Line(time_us=place, time=time, number=str(record.number), firmware=text))
            before = record
        doubt = ""
    return lines


def device_lines(device: DeviceRecord, *, routine: bool) -> list[Line]:
    return [
        Line(
            time_us=entry.time_us,
            time=_seconds((device.first_time + entry.time_us) % 2**32),
            device=device_record.describe(entry),
        )
        for entry in device.entries
        if routine or entry.kind not in device_record.ROUTINE
    ]


def _seconds(time_us: int) -> str:
    return f"{time_us // 10**6}.{time_us % 10**6:06}"


def _print(lines: Sequence[Line], *, with_device: bool) -> None:
    width = max([len("firmware trace"), *(len(line.firmware) for line in lines)])
    titles = Line(
        time_us=0,
        time="seconds",
        number="record",
        firmware="firmware trace",
        device="device record" if with_device else "",
    )
    for line in (titles, *lines):
        text = f"{line.time:>11}  {line.number:>6}  {line.firmware:<{width}}  {line.device}"
        print(text.rstrip())


def show(image: Path, *, routine: bool) -> list[str]:
    """Prints the timeline and returns what is damaged."""
    trace = read_image(image.read_bytes())
    beside = image.parent / DEVICE_FILE
    device = device_record.read(beside) if beside.exists() else None

    kept = trace.records
    print(f"{image}: {trace.count} records written, {len(kept)} kept")
    lines = firmware_lines(trace, device)
    if device:
        if not device.problems and trace.count != device.count:
            trace.problems.append(
                f"the count at {HEADER + 4:#06x} is {trace.count}, the device saw {device.count}"
            )
        print(f"{beside}: {len(device.entries)} entries")
        events = device_lines(device, routine=routine)
        if trace.count > KEPT and lines and kept[0].number in device.commits:
            shown = [event for event in events if event.time_us >= lines[0].time_us]
            print(f"{len(events) - len(shown)} of them before the first kept record are left out")
            events = shown
        # sorted() keeps the order of equal times: first the device, then the firmware.
        lines = sorted([*events, *lines], key=lambda line: line.time_us)
        trace.problems += device.problems
    print()
    if lines:
        _print(lines, with_device=device is not None)
    elif not trace.problems:
        print("the trace is empty")
    return trace.problems


def main(arguments: Sequence[str]) -> int:
    """0: every record is good. 1: something is damaged. 2: there is nothing to read."""
    parser = argparse.ArgumentParser(
        prog="nict trace", description="Prints the firmware trace as a timeline."
    )
    parser.add_argument(
        "file",
        type=Path,
        help=f"the 8 KiB of retained RAM. A {DEVICE_FILE} beside it joins the timeline",
    )
    parser.add_argument(
        "--all", action="store_true", help="also show each access and pass of the device record"
    )
    options = parser.parse_args(arguments)
    try:
        problems = show(options.file, routine=options.all)
    except OSError as error:
        print(f"cannot read {error.filename}: {error.strerror}")
        return 2
    if problems:
        print()
    for problem in problems:
        print(f"damaged: {problem}")
    return 1 if problems else 0
