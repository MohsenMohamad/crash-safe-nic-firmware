"""`nict trace` against docs/spec/firmware.md, Trace and panic record. The bytes and the
texts here are worked out by hand from the specification."""

import json
import re
import struct

import pytest

from nict import device_record, timeline

MAGIC = 0x54524143
# Whatever was in the retained RAM before. Nothing of it may be printed.
OLD = b"\xee"
START = bytes.fromhex("0a000000 01ff0000")
# The example of the specification: START on queue 1 at 25,000 us.
EXAMPLE = bytes.fromhex("a8610000 03010100")
LINK = bytes.fromhex("64000000 02ff0700")
ADDRESS = bytes.fromhex("20030000 04ff0101")
DONE = bytes.fromhex("20030000 05ff0000")
WATCHDOG_START = bytes.fromhex("e0930400 01ff0100")


def image(records, count=None, magic=MAGIC):
    data = bytearray(OLD * 0x2000)
    struct.pack_into("<II", data, 0x0FF8, magic, len(records) if count is None else count)
    for number, record in enumerate(records):
        place = 0x1000 + number % 256 * 8
        data[place : place + 8] = record
    return bytes(data)


def served(number):
    """LINK served at `number` milliseconds."""
    return struct.pack("<II", number * 1000, 0x0007FF02)


@pytest.fixture
def show(tmp_path, capsys):
    def run(data, *options, device=None):
        (tmp_path / "firmware.bin").write_bytes(data)
        if device is not None:
            (tmp_path / "registers.jsonl").write_text(device, encoding="utf-8")
        code = timeline.main([str(tmp_path / "firmware.bin"), *options])
        return code, capsys.readouterr().out.replace(f"{tmp_path}/", "")

    return run


def test_the_example_of_the_specification(show):
    assert show(image([EXAMPLE])) == (
        0,
        """\
firmware.bin: 1 records written, 1 kept

    seconds  record  firmware trace
   0.025000       0  queue command: command = START (1), queue = 1
""",
    )


def test_an_empty_trace(show):
    code, text = show(image([]))
    assert code == 0
    assert text == "firmware.bin: 0 records written, 0 kept\n\nthe trace is empty\n"


def test_a_partly_filled_trace_that_a_cpu_restart_cut_off(show):
    """The command of record 2 has no end, because the watchdog restarted the CPU."""
    assert show(image([START, LINK, ADDRESS, WATCHDOG_START, ADDRESS, DONE])) == (
        0,
        """\
firmware.bin: 6 records written, 6 kept

    seconds  record  firmware trace
   0.000010       0  CPU start: cause = power-on (0)
   0.000100       1  event served: event = LINK (7)
   0.000800       2  control command: class = 1, command = 1 (MAC_ADDR_SET)
   0.300000       3  CPU start: cause = watchdog (1)
                     -- TIME_US wrapped to 0 --
   0.000800       4  control command: class = 1, command = 1 (MAC_ADDR_SET)
   0.000800       5  command completed: status = OK (0)
""",
    )


@pytest.mark.parametrize(
    ("count", "first"), [(255, 0), (256, 0), (257, 1), (300, 44), (512, 256), (1000, 744)]
)
def test_the_last_256_records_oldest_first(show, count, first):
    code, text = show(image([served(number) for number in range(count)]))
    title, _, _, *lines = text.splitlines()
    assert code == 0
    assert title == f"firmware.bin: {count} records written, {count - first} kept"
    assert lines == [
        f"   0.{number:03}000{number:>8}  event served: event = LINK (7)"
        for number in range(first, count)
    ]


# Every row of the table of trace records, and its legal neighbors.
@pytest.mark.parametrize(
    ("bytes_4_to_7", "text"),
    [
        ("01 ff 02 00", "CPU start: cause = software (2)"),
        ("01 ff 03 00", "CPU start: cause = panic (3)"),
        ("02 ff 00 00", "event served: event = FATAL (0)"),
        ("02 ff 01 00", "event served: event = HOST (1)"),
        ("03 00 02 00", "queue command: command = STOP (2), queue = 0"),
        ("03 08 06 00", "queue command: command = FORCE (6), queue = 8"),
        ("04 ff 00 02", "control command: class = 2, command = 0 (VLAN_ADD)"),
        ("04 ff 01 04", "control command: class = 4, command = 1 (RSS_CONFIG)"),
        ("04 ff ff ff", "control command: class = 255, command = 255 (unknown)"),
        ("05 ff 01 00", "command completed: status = ERR (1)"),
        ("06 ff 00 00", "reset done"),
        ("07 ff 2c 01", "record commit: generation = 300 (16 of its 32 bits)"),
        ("08 07 d0 07", "rate changed: rate = 2000 Mbit/s, queue = 7"),
        ("09 03 05 00", "fault: type = DMA_STUCK (5), queue = 3"),
        ("09 ff 02 00", "fault: type = CONFIG_LOST (2)"),
        ("0a ff 00 01", "mailbox request: opcode = HELLO (0x01), status = OK (0)"),
        ("0a ff 07 10", "mailbox request: opcode = QOS_SET (0x10), status = E_ARG (7)"),
        ("0a ff 04 77", "mailbox request: opcode = unknown (0x77), status = E_OPCODE (4)"),
    ],
)
def test_each_kind_of_record(bytes_4_to_7, text):
    assert timeline.describe(bytes.fromhex("00 00 00 00" + bytes_4_to_7)) == text


@pytest.mark.parametrize(
    ("bytes_4_to_7", "problem"),
    [
        ("00 ff 00 00", "code 0 does not exist"),
        ("0b ff 00 00", "code 11 does not exist"),
        ("ee ee ee ee", "code 238 does not exist"),
        ("01 ff 04 00", "cause 4 does not exist"),
        ("01 00 00 00", "queue 0x00 is not possible with code 1"),
        ("02 ff 02 00", "event 2 does not exist"),
        ("03 01 00 00", "command 0 does not exist"),
        ("03 01 07 00", "command 7 does not exist"),
        ("03 09 01 00", "queue 0x09 is not possible with code 3"),
        ("03 ff 01 00", "queue 0xff is not possible with code 3"),
        ("05 ff 02 00", "status 2 does not exist"),
        ("06 ff 01 00", "the argument is 1 instead of 0"),
        ("08 02 01 00", "queue 0x02 is not possible with code 8"),
        ("08 09 01 00", "queue 0x09 is not possible with code 8"),
        ("09 ff 01 00", "type 1 does not exist"),
        ("0a ff 0b 01", "status 11 does not exist"),
    ],
)
def test_a_damaged_record_is_never_guessed_at(show, bytes_4_to_7, problem):
    raw = bytes.fromhex("20 03 00 00" + bytes_4_to_7)
    code, text = show(image([START, raw, EXAMPLE]))
    assert code == 1
    assert text.splitlines()[3:] == [
        "   0.000010       0  CPU start: cause = power-on (0)",
        f"                  1  DAMAGED: 20 03 00 00 {bytes_4_to_7}",
        "   0.025000       2  queue command: command = START (1), queue = 1",
        "",
        f"damaged: record 1 at 0x1008: {problem}",
    ]


@pytest.mark.parametrize(
    ("size", "kept", "problems"),
    [
        (0, 0, ["too short: 0 bytes instead of 8192", "the trace header at 0x0ff8 is missing"]),
        (0x0FFF, 0, ["too short: 4095 bytes", "the trace header at 0x0ff8 is missing"]),
        (0x1000, 0, ["too short: 4096 bytes", "3 records are missing behind 0x1000"]),
        (0x1017, 2, ["too short: 4119 bytes", "1 records are missing behind 0x1010"]),
        (0x1018, 3, ["too short: 4120 bytes instead of 8192"]),
        (0x1FFF, 3, ["too short: 8191 bytes instead of 8192"]),
        (0x2001, 3, ["too long: 8193 bytes instead of 8192"]),
    ],
)
def test_an_image_of_the_wrong_size(show, size, kept, problems):
    data = (image([START, LINK, EXAMPLE]) + b"\0")[:size]
    code, text = show(data)
    reported = [line for line in text.splitlines() if line.startswith("damaged: ")]
    assert code == 1
    assert len(re.findall(r"^ +\d\.\d{6} ", text, re.MULTILINE)) == kept
    assert len(reported) == len(problems)
    assert all(problem in line for problem, line in zip(problems, reported, strict=True))


def test_a_wrong_magic_is_no_trace(show):
    code, text = show(image([START, LINK], magic=0x54524144))
    assert code == 1
    assert "event served" not in text
    assert "damaged: no trace: the magic at 0x0ff8 is 0x54524144 instead of 0x54524143" in text


def test_a_file_that_is_not_there(tmp_path, capsys):
    assert timeline.main([str(tmp_path / "none.bin")]) == 2
    assert "cannot read" in capsys.readouterr().out


def test_time_us_wraps(show):
    code, text = show(
        image([bytes.fromhex("f0ffffff 02ff0000"), bytes.fromhex("10000000 02ff0700")])
    )
    assert code == 0
    assert text.splitlines()[3:] == [
        "4294.967280       0  event served: event = FATAL (0)",
        "                     -- TIME_US wrapped to 0 --",
        "   0.000016       1  event served: event = LINK (7)",
    ]


@pytest.mark.parametrize("half", [served(256), served(256)[:4] + served(0)[4:]])
def test_the_oldest_record_of_a_full_trace_may_be_half_a_new_one(show, half):
    """The CPU stopped while it wrote record 256 over record 0. The count is still 256."""
    records = [half, *(served(number) for number in range(1, 256))]
    code, text = show(image(records))
    lines = text.splitlines()
    assert code == 1
    assert lines[3] == "                  0  IN DOUBT: 00 e8 03 00 02 ff 07 00"
    assert lines[4] == "   0.001000       1  event served: event = LINK (7)"
    assert lines[-1].startswith("damaged: record 0 at 0x1000: its time is later than that of")
    # As long as the trace is not full, nothing is written over a record.
    assert "IN DOUBT" not in show(image(records[:255]))[1]


# The same run as the device saw it. TIME_US was 5 at the power-on.
class Device:
    def __init__(self):
        self.entries = []
        self.time_ns = 0

    def add(self, kind, address=0, value=0, step=100):
        self.entries.append(
            {"number": len(self.entries), "time_ns": self.time_ns, "kind": kind}
            | {"address": address, "value": value}
        )
        self.time_ns += step

    def trace(self, number, record):
        time, word = struct.unpack("<II", record)
        self.add("read", 0x40000014, time)
        self.add("write", 0x40031000 + number % 256 * 8, time)
        self.add("write", 0x40031004 + number % 256 * 8, word)
        self.add("write", 0x40030FFC, number + 1)

    def text(self):
        return "".join(json.dumps(entry, separators=(",", ":")) + "\n" for entry in self.entries)


def run_with_restart():
    """A LINK change, and a watchdog restart after the bytes of a record, but before its
    count. Pass time 105 us, restart at 200 us, start time 205 us."""
    records = [
        struct.pack("<II", 5, 0x0000FF01),
        struct.pack("<II", 105, 0x0007FF02),
        struct.pack("<II", 205, 0x0001FF01),
    ]
    device = Device()
    device.add("cpu_start")
    device.trace(0, records[0])
    device.time_ns = 100_000
    device.add("level", 0x40000078, 0, step=0)
    device.add("pending", 0x40000040, 0x80)
    device.add("pass_begin", step=0)
    device.trace(1, records[1])
    device.add("pass_end", step=0)
    device.time_ns = 199_000
    device.add("pass_begin", step=0)
    device.add("read", 0x40000014, 204)
    device.add("write", 0x40031010, 204)
    device.add("write", 0x40031014, 0x0000FF02)
    device.time_ns = 200_000
    device.add("cpu_start", value=1)
    device.trace(2, records[2])
    device.add("closed")
    return records, device


def test_both_records_on_one_timeline(show):
    records, device = run_with_restart()
    code, text = show(image(records), device=device.text())
    assert code == 0
    assert text == (
        """\
firmware.bin: 3 records written, 3 kept
registers.jsonl: 23 entries

    seconds  record  firmware trace                   device record
   0.000005                                           CPU starts: cause = power-on (0)
   0.000005       0  CPU start: cause = power-on (0)
   0.000105                                           LINK_STATE becomes 0
   0.000105                                           event LINK is set
   0.000105       1  event served: event = LINK (7)
   0.000205                                           CPU starts: cause = watchdog (1)
   0.000205       2  CPU start: cause = watchdog (1)
"""
    )


def test_all_entries_of_the_device_on_demand(show):
    records, device = run_with_restart()
    _, text = show(image(records), "--all", device=device.text())
    assert "read TIME_US = 0x69" in text
    assert "write retained RAM 0x1014 = 0xff02" in text
    assert len(text.splitlines()) == 4 + 23 + 3


def test_the_device_record_starts_with_the_oldest_kept_record(show):
    device = Device()
    device.add("cpu_start")
    records = []
    for number in range(258):
        device.time_ns = number * 1_000_000
        device.add("pending", 0x40000040, 0x80, step=0)
        device.add("pass_begin", step=0)
        records.append(served(number))
        device.trace(number, records[-1])
    device.add("closed")
    code, text = show(image(records), device=device.text())
    lines = text.splitlines()
    assert code == 0
    assert lines[2] == "3 of them before the first kept record are left out"
    assert lines[5].split() == ["0.002000", "event", "LINK", "is", "set"]
    assert lines[6].split()[:2] == ["0.002000", "2"]


def test_a_record_that_is_not_the_one_the_device_saw(show):
    records, device = run_with_restart()
    records[1] = struct.pack("<II", 105, 0x0001FF02)
    code, text = show(image(records), device=device.text())
    assert code == 1
    assert "damaged: record 1 at 0x1008: the device saw 0x00000069 0x0007ff02 there\n" in text
    assert "0.000205       2  CPU start: cause = watchdog (1)" in text


def test_a_count_that_is_not_the_one_the_device_saw(show):
    records, device = run_with_restart()
    code, text = show(image(records, count=2), device=device.text())
    assert code == 1
    assert "damaged: the count at 0x0ffc is 2, the device saw 3\n" in text


def test_a_time_that_is_not_the_one_of_the_pass(show):
    records, device = run_with_restart()
    records[1] = struct.pack("<II", 104, 0x0007FF02)
    written = device.text().replace('1073942536,"value":105', '1073942536,"value":104')
    code, text = show(image(records), device=written)
    assert code == 1
    assert "damaged: record 1 at 0x1008: its time is 104, but its pass read 105\n" in text


def test_the_device_record_settles_the_doubt(show):
    """2,200 s without a record are more than 2^31 us."""
    device = Device()
    device.add("cpu_start")
    records = []
    for number in range(256):
        time_us = 5 if number == 0 else 2_200_000_000 + number
        records.append(struct.pack("<II", time_us, 0x0007FF02))
        device.time_ns = (time_us - 5) * 1000
        device.add("pass_begin", step=0)
        device.trace(number, records[-1])
    device.add("closed")
    code, text = show(image(records))
    assert (code, text.count("IN DOUBT")) == (1, 1)
    code, text = show(image(records), device=device.text())
    assert (code, text.count("IN DOUBT")) == (0, 0)


@pytest.mark.parametrize(
    ("change", "problem"),
    [
        (lambda lines: lines[:-1], "has no entry `closed` at its end: the run was cut off"),
        (lambda _: [], "has no entry `closed`"),
        (lambda lines: [*lines[:5], "{", *lines[6:]], "line 6: "),
        (lambda lines: [*lines[:5], *lines[6:]], "line 6: the number is 6 and not 5"),
        (lambda lines: [*lines[:5], "[1]"], "line 6: not an object with the fields"),
        (
            lambda lines: [*lines[:5], lines[5].replace("}", ',"guest":"1"}')],
            "line 6: not an object with the fields",
        ),
        (
            lambda lines: [*lines[:5], lines[5].replace("level", "lever")],
            "line 6: the kind lever does not exist",
        ),
    ],
)
def test_a_damaged_device_record(show, change, problem):
    records, device = run_with_restart()
    damaged = "".join(f"{line}\n" for line in change(device.text().splitlines()))
    code, text = show(image(records), device=damaged)
    assert code == 1
    assert problem in text
    assert text.count("damaged: ") == 1
    # The firmware trace does not depend on it.
    assert all(f"       {number}  " in text for number in range(3))


# Addresses and numbers from the tables of docs/spec/device-interface.md.
@pytest.mark.parametrize(
    ("kind", "address", "value", "text"),
    [
        ("cpu_start", 0, 3, "CPU starts: cause = panic (3)"),
        ("pending", 0x40000040, 0x82, "event HOST, LINK is set"),
        ("pending", 0x40000044, 0x101, "QUEUE event of queue 0, 8 is set"),
        ("lost", 0x40000040, 0x20, "event TIMER is LOST"),
        ("level", 0x40000200, 1, "Q_STATE of queue 0 becomes 1"),
        ("level", 0x40000408, 0, "Q_HOST of queue 8 becomes 0"),
        ("fault", 0x40000500, 0, "FAULT: illegal use of counter 0"),
        ("fault", 0x40000003, 0, "FAULT: illegal use of address 0x40000003"),
        ("classify_begin", 12, 5, "frame 12 arrives, settings generation = 5"),
        ("classify_end", 12, 3, "frame 12 goes to queue pair 3"),
        ("classify_end", 12, 0x104, "frame 12 is dropped: MODE"),
        ("read", 0x40010004, 7, "read command 0x004 = 7"),
        ("write", 0x40001200, 32, "write settings 0x200 = 0x20"),
        ("pass_begin", 0, 0, "pass begin"),
    ],
)
def test_each_kind_of_device_entry(kind, address, value, text):
    entry = device_record.Entry(number=0, time_ns=0, kind=kind, address=address, value=value)
    assert device_record.describe(entry) == text


# The same for rings and chains. `guest` holds a chain or an address of the host.
@pytest.mark.parametrize(
    ("kind", "address", "value", "guest", "text"),
    [
        ("available_index", 1, 5, 0, "queue 1 reads the available index 5"),
        ("available_flags", 1, 1, 0, "queue 1 reads the flags 1 of the available ring"),
        ("fetch", 1, 255, 0, "queue 1 fetches chain 0: head = 255"),
        ("dma_begin", 8, 1, 7, "queue 8 starts the status byte of chain 7"),
        ("dma_end", 0, 0, 7, "queue 0 ends the data of chain 7"),
        ("dma_end", 0, 0x102, 7, "queue 0 ends the used element of chain 7, without an effect"),
        ("guest_write", 0, 76, 0x200000, "queue 0 writes 76 bytes of guest memory at 0x200000"),
        ("used_element", 3, 9, 7, "queue 3 returns chain 7 in slot 9"),
        ("used_index", 3, 10, 7, "queue 3 shows the used index 10 for chain 7"),
        ("notify", 3, 0, 0, "queue 3 notifies the host"),
        ("config_notify", 0, 0, 0, "the host is told that its configuration space has changed"),
        ("frame_sent", 3, 60, 7, "queue 3 has sent the 60 bytes of chain 7"),
        ("frame_end", 12, 2, 0, "frame 12 is delivered in virtqueue 2"),
        ("frame_end", 12, 0x109, 0, "frame 12 is dropped: DISCARD"),
        ("discard", 3, 0, 7, "queue 3 gives up chain 7"),
        ("refused", 0x40000244, 0, 0, "the command in Q_CMD of queue 1 is refused"),
        (
            "refused",
            0x40000244,
            11,
            0,
            "the command in Q_CMD of queue 1 is refused, because the host asked for a reset",
        ),
        (
            "refused",
            0x40000244,
            13,
            0,
            "the command in Q_CMD of queue 1 is refused, because its state has changed",
        ),
    ],
)
def test_each_kind_of_ring_entry(kind, address, value, guest, text):
    entry = device_record.Entry(
        number=0, time_ns=0, kind=kind, address=address, value=value, guest=guest
    )
    assert device_record.describe(entry) == text


def test_a_step_that_does_not_exist():
    entry = device_record.Entry(number=0, time_ns=0, kind="dma_begin", address=1, value=9, guest=2)
    assert device_record.describe(entry) == "queue 1 starts the step 9 of chain 2"


def test_every_kind_has_a_sentence():
    """Only the marks of passes and waits, and the end, are their own names."""
    named = {
        kind
        for kind in device_record.KINDS
        if device_record.describe(
            device_record.Entry(number=0, time_ns=0, kind=kind, address=0, value=0, guest=0)
        )
        == kind.replace("_", " ")
    }
    assert named == {"pass_begin", "pass_end", "wait_begin", "wait_end", "closed"}


def test_a_record_with_and_without_the_field_guest(show):
    """The field came with part 2 of stage 3. A record without it names no chain."""
    device = Device()
    device.add("cpu_start")
    device.add("fetch", 1, 3)
    device.add("closed")
    code, old = show(image([]), device=device.text())
    assert code == 0
    assert "queue 1 fetches a chain: head = 3" in old
    device.entries = [entry | {"guest": 4} for entry in device.entries]
    code, new = show(image([]), device=device.text())
    assert code == 0
    assert "queue 1 fetches chain 4: head = 3" in new


def test_the_kinds_are_those_of_the_interface():
    header = (device_record.INTERFACE / "observation.hpp").read_text(encoding="utf-8")
    enumeration = re.search(r"enum class Observed : std::uint8_t \{(.*?)\};", header, re.DOTALL)
    assert enumeration is not None
    names = re.findall(r"^\s+(\w+)(?: \[\[maybe_unused\]\])?,", enumeration[1], re.MULTILINE)
    assert tuple(names) == device_record.KINDS
