"""The run of the RV32 image: what counts as a difference, and how passes are counted.
The images are a few lines of assembler, and the recordings are written by hand."""

import json
import subprocess
from dataclasses import replace

import pytest

from nict import passes, rv32_runs
from nict.device_record import Entry
from nict.passes import Inputs, Pass, Values
from nict.results import State
from nict.rv32_image import Image, instructions_in
from nict.timeline import CONTROL_COMMANDS

# Reads HW_ID, and then reads EV_PENDING and feeds the watchdog once per pass.
SOURCE = """
    .globl _start, firmware_pass
_start:
    lui s0, 0x40000
    lw a0, 0(s0)
loop:
    jal firmware_pass
    beqz a0, loop
    wfi
    j loop
firmware_pass:
    lw a0, 0x40(s0)
    sw a0, 0x24(s0)
    {behind}
    ret
    .size firmware_pass, . - firmware_pass
"""
EV_PENDING = 0x40000040
WDOG_FEED = 0x40000024


def one_pass(value=1):
    return [
        ("pass_begin", 0, 0),
        ("read", EV_PENDING, value),
        ("write", WDOG_FEED, value),
        ("pass_end", 0, 0),
    ]


START = [("cpu_start", 0, 0), ("read", 0x40000000, 7)]
WAIT = [("wait_begin", 0, 0), ("wait_end", 0, 0)]
CLOSED = [("closed", 0, 0)]


@pytest.fixture
def repeat(tmp_path, monkeypatch):
    """Runs an image on a recording with these entries."""

    def run(entries, behind="nop", damage=lambda text: text):
        (tmp_path / "image.s").write_text(SOURCE.format(behind=behind))
        flags = ["-march=rv32imc_zicsr", "-mabi=ilp32", "-nostdlib", "-Ttext=0x80000000"]
        command = ["riscv64-unknown-elf-gcc", *flags, "-o", "image.elf", "image.s"]
        subprocess.run(command, cwd=tmp_path, check=True)
        monkeypatch.setattr(rv32_runs, "RECORDINGS", tmp_path)
        fields = ("number", "time_ns", "kind", "address", "value")
        lines = [
            json.dumps(dict(zip(fields, (number, 0, *entry), strict=True)))
            for number, entry in enumerate(entries)
        ]
        (tmp_path / "sample").mkdir()
        file = tmp_path / "sample/registers.jsonl"
        file.write_text(damage("".join(f"{line}\n" for line in lines)))
        return rv32_runs.repeat(Image(tmp_path / "image.elf"), "sample")

    return run


def test_an_equal_run_gives_every_whole_pass(repeat):
    # A level of the device changes nothing for the CPU.
    level = [("level", 0x40000078, 1)]
    entries = [*START, *one_pass(), *WAIT, *level, *one_pass(0), *one_pass(), *WAIT[:1], *CLOSED]
    difference, found = repeat(entries)
    assert difference == ""
    # Start: lui, lw, jal. Pass: lw, sw, nop, ret, beqz, then wfi, j, jal or only jal. The
    # last pass is not whole, because no other one begins.
    assert [(p.number, p.handler, p.instructions, p.accesses) for p in found] == [
        (0, "START", 3, 1),
        (1, "IDLE", 8, 2),
        (2, "IDLE", 6, 2),
    ]


@pytest.mark.parametrize("cut", [1, 2, 3, 4])
def test_a_cpu_restart_cuts_the_pass_off(repeat, cut):
    """After each access, between two passes and in the wait."""
    entries = [*START, *one_pass(), *WAIT[:1]][: len(START) + cut + 1]
    difference, found = repeat([*entries, *START, *one_pass(0), *one_pass(), *CLOSED])
    assert difference == ""
    # The wait of the image begins behind the end of its pass.
    assert [(p.start, p.number) for p in found] == [(1, 0), (2, 0), (2, 1)]


def test_a_restart_directly_behind_another(repeat):
    difference, found = repeat([START[0], *START, *one_pass(0), *one_pass(), *CLOSED])
    assert difference == ""
    assert {p.start for p in found} == {2}


@pytest.mark.parametrize(
    ("behind", "said"),
    [
        ("j .", "1,000,000 instructions without a device access"),
        ("ebreak", "the image stops with an exception"),
        ("lui a1, 0x50000; lw a1, 0(a1)", "the image stops with an exception"),
        ("lw a1, 0(s0)", "pass_end | image: 32-bit read of HW_ID"),
        ("wfi; lw a1, 0(s0)", "pass_begin | image: 32-bit read of HW_ID"),
        ("lb a1, 0(s0)", "pass_end | image: 8-bit read of HW_ID"),
    ],
)
def test_an_image_that_leaves_the_recording(repeat, behind, said):
    difference, found = repeat([*START, *one_pass(), *WAIT, *one_pass(), *CLOSED], behind)
    assert difference.startswith("CHK-DIFF | CPU start 1, pass 1, in ")
    assert said in difference
    assert not found


@pytest.mark.parametrize(
    ("entries", "said"),
    [
        ([*START, *one_pass()[:2], *CLOSED], "closed | image: 32-bit write of WDOG_FEED"),
        ([*START, *one_pass()[:3], ("write", WDOG_FEED, 1)], "image: the image waits"),
        ([*START, *one_pass(), *one_pass(), *WAIT], "pass_begin | image: the image waits"),
        ([*START, *one_pass(0), *WAIT], "wait_begin | image: the image begins the next pass"),
    ],
)
def test_a_recording_that_goes_on_in_another_way(repeat, entries, said):
    entries = entries if entries[-1] in CLOSED else [*entries, *CLOSED]
    difference, _ = repeat(entries)
    assert said in difference


@pytest.mark.parametrize(
    ("damage", "said"),
    [
        (lambda _: "", "no entry `closed`"),
        (lambda text: text[: text.rindex('{"number"')], "no entry `closed`"),
        (lambda text: text[: text.rindex("closed")], "line 9"),
        (lambda text: text.replace('"number": 2', '"number": 3', 1), "line 3"),
        (lambda _: '{"number":0,"time_ns":0,"kind":"closed","address":0,"value":0}\n', "no device"),
    ],
)
def test_a_damaged_recording_fails(repeat, damage, said):
    difference, found = repeat([*START, *one_pass(), *WAIT, *CLOSED], damage=damage)
    assert said in difference
    assert not found


def test_instructions_of_a_block():
    nop, long_nop, wfi = b"\x01\x00", b"\x13\x00\x00\x00", b"\x73\x00\x50\x10"
    assert instructions_in(nop + long_nop + nop) == 3
    assert instructions_in(nop + wfi + nop) == 2


def entry(**values):
    usual = Pass(
        recording="a", start=1, number=1, handler="CTRL", instructions=100, accesses=10, input=""
    )
    return replace(usual, **values)


def test_the_longest_pass_by_cost():
    cheap = entry(instructions=150, accesses=4)
    accesses = entry(instructions=100, accesses=20)
    more_instructions = entry(instructions=200, accesses=10)
    last = entry(instructions=200, accesses=10, number=9)
    found = passes.longest([cheap, accesses, more_instructions, last])["CTRL"]
    assert found["cost"] is more_instructions
    assert found["accesses"] is accesses


def test_a_waiting_command_is_named_in_its_later_pass():
    def values(*accesses):
        return Values(
            [Entry(number=0, time_ns=0, kind=k, address=a, value=v) for k, a, v in accesses]
        )

    state, done = passes.ADDRESSES["CC_STATE"], passes.ADDRESSES["CC_DONE"]
    begin = values(("read", state, 4 << 16 | 1), ("read", 0x40010000, 0x00640002))
    inputs = Inputs()
    assert inputs.describe("CTRL", begin) == "VLAN_ADD, 4 bytes, waits before BEGIN"
    assert inputs.describe("TABLE", values()) == "nothing to continue"
    assert inputs.describe("TABLE", values(("write", done, 5))) == "VLAN_ADD, 4 bytes, status 0"


def test_a_recording_that_breaks_a_rule_is_measured_too(monkeypatch, tmp_path):
    monkeypatch.setattr(rv32_runs, "RECORDINGS", tmp_path)
    printed = "events-primary\twhat a check found\nwaits\n"
    monkeypatch.setattr(rv32_runs, "_checked", lambda *_, **__: printed)
    assert rv32_runs.record([]) == {"events-primary": "what a check found", "waits": ""}


def test_recordings_that_leave_a_handler_out_give_no_verdict():
    everything = [entry(handler=name, start=2) for name in passes.HANDLERS]
    everything += [
        entry(input=f"{name}, 4 bytes, status {status}")
        for name in [*CONTROL_COMMANDS.values(), passes.UNKNOWN_COMMAND]
        for status in (0, 1)
    ]
    assert rv32_runs.coverage(everything).state is State.PASS
    for without, missing in (
        ([p for p in everything if p.handler != "MBOX"], "MBOX"),
        (
            [p for p in everything if p.input != "VLAN_DEL, 4 bytes, status 1"],
            "VLAN_DEL with status 1",
        ),
        ([p for p in everything if p.start == 1], "CPU restart"),
        ([], "FATAL"),
    ):
        result = rv32_runs.coverage(without)
        assert result.state is State.ERROR
        assert missing in result.reason
