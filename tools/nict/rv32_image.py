"""Runs an RV32 image in Unicorn on a recording of the native build. Each device access
of the image must be the next one of the recording (CHK-DIFF), and a read returns the
recorded value. So nothing here knows how a device works."""

import bisect
import subprocess
from collections.abc import Sequence
from pathlib import Path

from unicorn import UC_ARCH_RISCV, UC_HOOK_BLOCK, UC_MODE_RISCV32, Uc, UcError
from unicorn.riscv_const import UC_RISCV_REG_PC, UC_RISCV_REG_RA

from nict.device_record import Entry, name_of
from nict.passes import START, Inputs, Pass, Values, handler_of
from nict.results import InfrastructureError

TOOLS = "riscv64-unknown-elf-"

# docs/spec/device-interface.md, Address map.
RAM_BASE = 0x80000000
RAM_SIZE = 128 * 1024
DEVICE_BASE = 0x40000000
DEVICE_SIZE = 0x40000

# docs/spec/behavior.md, Time and order: so many without a device access count as an
# expired watchdog.
INSTRUCTION_LIMIT = 1_000_000

PASS_FUNCTION = "firmware_pass"
WFI = (0x10500073).to_bytes(4, "little")
# RAM that nothing has written. FWK-01: the firmware relies on nothing in it.
FILL = b"\xa5"


# The entries about the CPU, and the end of the record.
CPU_KINDS = frozenset(
    {
        "cpu_start",
        "pass_begin",
        "pass_end",
        "wait_begin",
        "wait_end",
        "read",
        "write",
        "closed",
    }
)
ACCESSES = ("read", "write")


class ImageError(Exception):
    """The image does not do what the native build did."""


class Image:
    """The bytes and the functions of an ELF file."""

    def __init__(self, elf: Path) -> None:
        binary = elf.with_suffix(".bin")
        _tool("objcopy", "-O", "binary", str(elf), str(binary))
        self.code = binary.read_bytes()
        listed = [line.split() for line in _tool("nm", "-n", str(elf)).splitlines()]
        self._functions = [(int(line[0], 16), line[2]) for line in listed if line[1] in "tT"]
        entries = [address for address, name in self._functions if name == PASS_FUNCTION]
        if len(entries) != 1:
            raise InfrastructureError(f"{elf} has no function {PASS_FUNCTION}")
        self.pass_entry = entries[0]

    def function(self, address: int) -> str:
        """The function that this address belongs to."""
        found = bisect.bisect_right(self._functions, address, key=lambda entry: entry[0])
        return self._functions[found - 1][1] if found else f"{address:#010x}"


class Player:
    """One recording on one image. A new one for each run."""

    def __init__(self, image: Image, name: str, record: Sequence[Entry]) -> None:
        self._image = image
        self._name = name
        # The others are about the device and the host.
        self._entries = [entry for entry in record if entry.kind in CPU_KINDS]
        self._inputs = Inputs()
        self._next = 0
        self._passes: list[Pass] = []
        self._starts = 0
        self._number = 0
        self._first = 0  # The entry with which this pass begins.
        self._ended = True  # The recording has ended this pass, or it is a start sequence.
        self._instructions = 0
        self._last_access = 0  # The value of _instructions at the last device access.
        self._counts: dict[tuple[int, int], int] = {}
        # Unicorn finishes a call into Python before it stops, so nothing may be raised.
        self._stopped = False
        self._problem = ""

        self._cpu = Uc(UC_ARCH_RISCV, UC_MODE_RISCV32)
        self._cpu.mem_map(RAM_BASE, RAM_SIZE)
        self._cpu.mem_write(RAM_BASE, image.code.ljust(RAM_SIZE, FILL))
        self._cpu.mmio_map(DEVICE_BASE, DEVICE_SIZE, self._read, None, self._write, None)
        self._cpu.hook_add(UC_HOOK_BLOCK, self._block)

    def run(self) -> list[Pass]:
        """The passes that ran to their end. A CPU restart cuts off the others."""
        while self._kind() != "closed":
            # The first entry, and otherwise what ended the last run of the CPU.
            self._next += 1
            self._starts += 1
            self._number = 0
            self._begin()
            self._ended = True
            self._last_access = 0
            if self._kind() != "cpu_start":
                self._run_cpu()
        return self._passes

    def _run_cpu(self) -> None:
        """From a CPU start to the next one, or to the end of the recording. RAM keeps its
        contents over a start, as in the device."""
        begin = RAM_BASE
        self._stopped = False
        while not self._stopped:
            try:
                # The end is an address that the image cannot reach.
                self._cpu.emu_start(begin, 0)
            except UcError as error:
                self._stop(f"the image stops with an exception: {error}")
            if not self._stopped:
                begin = self._wait()
        if self._problem:
            raise ImageError(f"{self._place()}: {self._problem}")

    def _wait(self) -> int:
        """Unicorn ends a run behind `wfi` (CAP-21). Returns where the CPU goes on."""
        behind: int = self._cpu.reg_read(UC_RISCV_REG_PC)
        if bytes(self._cpu.mem_read(behind - len(WFI), len(WFI))) != WFI:
            self._stop("the image ends")
            return behind
        self._end_pass("the image waits")
        self._take("wait_begin", "the image waits")
        if self._kind() == "wait_end":
            self._next += 1
        else:
            self._stop_if_over()
        return behind

    # Unicorn calls these three.

    def _block(self, _cpu: Uc, address: int, size: int, _data: object) -> None:
        """Before each run of instructions without a jump."""
        if self._stopped:
            return
        if address == self._image.pass_entry:
            self._enter_pass()
            if self._stopped:
                return
        count = self._counts.get((address, size))
        if count is None:
            count = instructions_in(bytes(self._cpu.mem_read(address, size)))
            self._counts[address, size] = count
        self._instructions += count
        if self._instructions - self._last_access > INSTRUCTION_LIMIT:
            self._stop(f"{INSTRUCTION_LIMIT:,} instructions without a device access")

    def _read(self, _cpu: Uc, offset: int, size: int, _data: object) -> int:
        return self._access("read", offset, size, None)

    def _write(self, _cpu: Uc, offset: int, size: int, value: int, _data: object) -> None:
        self._access("write", offset, size, value)

    def _access(self, kind: str, offset: int, size: int, value: int | None) -> int:
        if self._stopped:
            return 0
        address = DEVICE_BASE + offset
        entry = self._entries[self._next]
        same = entry.kind == kind and entry.address == address and value in (None, entry.value)
        if not same or size != 4:
            shown = f"{8 * size}-bit {kind} of {name_of(address)}"
            self._differ(shown if value is None else f"{shown} := {value:#010x}")
            return 0
        self._next += 1
        self._last_access = self._instructions
        # A restart directly behind the access: the image must not run on.
        if self._kind() == "cpu_start":
            self._stop()
        return entry.value

    # The recording.

    def _kind(self) -> str:
        return self._entries[self._next].kind

    def _take(self, kind: str, otherwise: str) -> None:
        if not self._stopped and self._kind() != kind:
            self._differ(otherwise)
        if not self._stopped:
            self._next += 1

    def _enter_pass(self) -> None:
        self._end_pass("the image begins the next pass")
        if self._stopped:
            return
        accesses = [
            entry for entry in self._entries[self._first : self._next] if entry.kind in ACCESSES
        ]
        values = Values(accesses)
        handler = handler_of(values) if self._number else START
        self._passes.append(
            Pass(
                recording=self._name,
                start=self._starts,
                number=self._number,
                handler=handler,
                instructions=self._instructions,
                accesses=len(accesses),
                input=self._inputs.describe(handler, values),
            )
        )
        if self._kind() in ("cpu_start", "closed"):
            self._stop_if_over()
            return
        self._take("pass_begin", "the image begins the next pass")
        self._number += 1
        self._begin()
        self._ended = False

    def _begin(self) -> None:
        self._first = self._next
        self._last_access -= self._instructions
        self._instructions = 0

    def _end_pass(self, otherwise: str) -> None:
        if not self._ended:
            self._take("pass_end", otherwise)
            self._ended = True

    def _stop_if_over(self) -> None:
        if self._kind() in ("cpu_start", "closed"):
            self._stop()
        else:
            self._differ("the image waits")

    # The end of a run.

    def _stop(self, problem: str = "") -> None:
        self._stopped = True
        self._problem = problem
        self._cpu.emu_stop()

    def _differ(self, image: str) -> None:
        entry = self._entries[self._next]
        native = f"entry {entry.number}, {entry.kind}"
        if entry.kind in ACCESSES:
            native = f"entry {entry.number}, 32-bit {entry.kind} of "
            native += f"{name_of(entry.address)}"
            native += f" := {entry.value:#010x}" if entry.kind == "write" else ""
        self._stop(f"native build: {native} | image: {image}")

    def _place(self) -> str:
        # The access functions are called last, so the return address is in their caller.
        caller = self._image.function(self._cpu.reg_read(UC_RISCV_REG_RA))
        where = f"pass {self._number}" if self._number else "start sequence"
        return f"CPU start {self._starts}, {where}, in {caller}"


def instructions_in(block: bytes) -> int:
    """How many instructions of a block run. A compressed one has 2 bytes, and its two
    lowest bits are not both set. A block of Unicorn goes on behind `wfi`, but the run
    ends there (CAP-24)."""
    count = position = 0
    while position < len(block):
        count += 1
        if block[position : position + len(WFI)] == WFI:
            break
        position += 4 if block[position] & 3 == 3 else 2
    return count


def _tool(name: str, *arguments: str) -> str:
    done = subprocess.run([TOOLS + name, *arguments], capture_output=True, text=True, check=False)
    if done.returncode != 0:
        raise InfrastructureError(f"{TOOLS}{name}: {done.stderr.strip()}")
    return done.stdout
