"""W-LOP-05 and STA-02: a pass and a start sequence at their limit pass, and one
instruction more fails. The page docs/timing.md fails if anything in it is wrong."""

import subprocess
from dataclasses import replace

import pytest

from nict import passes, rv32_runs, timing
from nict.device_record import Entry
from nict.passes import IDLE, START, Pass
from nict.results import State
from nict.rv32_image import Image, Player

# Each `{...}` is a number of instructions without a device access.
SOURCE = """
    .globl _start, firmware_pass
    .macro spend count
    .rept \\count
    nop
    .endr
    .endm
_start:
    lui s0, 0x40000
    lw a0, 0(s0)
    li a1, {rounds}
round:
    addi a1, a1, -1
    bnez a1, round
    spend {start}
loop:
    jal firmware_pass
    j loop
firmware_pass:
    lw a0, 0x40(s0)
    sw a0, 0x24(s0)
    spend {work}
    ret
    .size firmware_pass, . - firmware_pass
"""
# Without what is spent: lw, sw, ret, j and jal with two accesses. The start sequence has
# lui, lw, two for li, and jal with one access. Each round has two instructions.
PASS_COST = 5 + 2 * 10
START_COST = 5 + 1 * 10
ROUNDS = 499_000


def measure(directory, *, start=0, work=0, rounds=1):
    source = SOURCE.format(start=start, work=work, rounds=rounds)
    (directory / "image.s").write_text(source)
    flags = ["-march=rv32imc_zicsr", "-mabi=ilp32", "-nostdlib", "-Ttext=0x80000000"]
    command = ["riscv64-unknown-elf-gcc", *flags, "-o", "image.elf", "image.s"]
    subprocess.run(command, cwd=directory, check=True)
    one_pass = [
        ("pass_begin", 0, 0),
        ("read", passes.ADDRESSES["EV_PENDING"], 0),
        ("write", passes.ADDRESSES["WDOG_FEED"], 0),
        ("pass_end", 0, 0),
    ]
    start_sequence = [("cpu_start", 0, 0), ("read", passes.ADDRESSES["HW_ID"], 7)]
    entries = [*start_sequence, *one_pass, *one_pass, ("closed", 0, 0)]
    record = [
        Entry(number=n, time_ns=0, kind=k, address=a, value=v)
        for n, (k, a, v) in enumerate(entries)
    ]
    return Player(Image(directory / "image.elf"), "sample", record).run()


@pytest.mark.parametrize(("cost", "state"), [(10_000, State.PASS), (10_001, State.FAIL)])
def test_a_pass_at_its_limit(tmp_path, cost, state):
    measured = measure(tmp_path, work=cost - PASS_COST)
    assert [(p.handler, p.cost) for p in measured if p.handler != START] == 2 * [(IDLE, cost)]
    (result,) = timing.limit_results(measured, enforced=True)
    assert result.state is state
    if state is State.FAIL:
        assert result.reason == (
            "CHK-COST | LOP-04 | Idle pass | expected: at most 100.00 µs"
            " | actual: 100.01 µs, 9,981 instructions and 2 accesses"
            " | 2 of them, the longest in sample, CPU start 1, pass 1"
        )


@pytest.mark.parametrize(("cost", "state"), [(1_000_000, State.PASS), (1_000_001, State.FAIL)])
@pytest.mark.parametrize("enforced", [False, True])
def test_a_start_sequence_at_its_limit(tmp_path, cost, state, enforced):
    """STA-02 does not wait for the new firmware."""
    left = cost - START_COST - 2 * ROUNDS
    measured = measure(tmp_path, start=left, rounds=ROUNDS)
    assert [p.cost for p in measured if p.handler == START] == [cost]
    (result,) = timing.limit_results(measured, enforced=enforced)
    assert result.state is state
    if state is State.FAIL:
        assert (
            "STA-02 | Start sequence, hardware refused | expected: at most 10,000.00 µs"
            in result.reason
        )
        assert "actual: 10,000.01 µs" in result.reason


def longest():
    """One pass for each row of the page."""
    usual = Pass(
        recording="a", start=1, number=1, handler="", instructions=900, accesses=10, input="x"
    )
    return [replace(usual, handler=name) for name in passes.HANDLERS]


def command(**values):
    entry = Pass(
        recording="a",
        start=1,
        number=9,
        handler="CTRL",
        instructions=11_309,
        accesses=143,
        input="RSS_CONFIG, 309 bytes, status 0",
    )
    return replace(entry, **values)


def test_without_the_property_a_pass_over_the_limit_is_only_shown():
    measured = [*longest(), command(), command(number=12), command(input="other")]
    (result,) = timing.limit_results(measured, enforced=False)
    assert result.state is State.PASS
    assert "LOP-04 | CTRL pass, RSS_CONFIG, 309 bytes, status 0" in result.note
    assert "2 of them" in result.note
    assert "LOP-04 | CTRL pass, other" in result.note
    states = [r.state for r in timing.limit_results(measured, enforced=True)]
    assert states == [State.FAIL, State.FAIL]


@pytest.fixture
def compare(tmp_path):
    """Compares a page with the one of these passes."""

    def run(text, measured):
        (tmp_path / "page.md").write_text(text)
        return timing.page_result(measured, tmp_path / "page.md", tmp_path / "new/timing.md")

    return run


def test_the_page_has_the_format_of_the_specification(compare, tmp_path):
    measured = [*longest(), command()]
    result = compare("", measured)
    assert (result.state, "there is no " in result.reason) == (State.FAIL, True)
    text = (tmp_path / "new/timing.md").read_text()
    # The example in docs/automation.md, Computing time.
    example = (
        "| CTRL | 11,309 | 143 | 127.39 | 100.00 | \u221227.39 | RSS_CONFIG, 309 bytes, status 0 |"
    )
    assert example in text
    assert "| Start sequence | 900 | 10 | 10.00 | 10,000.00 | 9,990.00 | x |" in text
    names = [line.split(" | ")[0] for line in text.splitlines() if line.startswith("| ")]
    assert names[2:] == [
        *("| FATAL", "| HOST", "| QUEUE", "| CTRL", "| TABLE", "| TIMER", "| MBOX", "| LINK"),
        *("| Idle pass", "| Pass after a failed hardware check", "| Start sequence"),
    ]
    assert compare(text, measured).state is State.PASS


@pytest.mark.parametrize(
    ("damage", "said"),
    [
        (lambda text: text.replace("| 900 |", "| 901 |", 1), "FATAL | docs/timing.md: FATAL | 901"),
        (
            lambda text: "".join(
                line for line in text.splitlines(keepends=True) if "MBOX" not in line
            ),
            "MBOX | docs/timing.md: no such row | measured: MBOX | 900 | 10 | 10.00",
        ),
        (lambda text: text.replace("assumption", "fact"), "the text or the order of the rows"),
        (lambda _: "", "there is no "),
    ],
)
def test_a_wrong_page_fails(compare, tmp_path, damage, said):
    compare("", longest())
    text = (tmp_path / "new/timing.md").read_text()
    result = compare(damage(text), longest())
    assert result.state is State.FAIL
    assert said in result.reason


def test_a_row_without_a_measurement_gives_no_verdict(compare):
    result = compare("", [p for p in longest() if p.handler != "TABLE"])
    assert (result.state, result.reason) == (State.ERROR, "no measurement for TABLE")


def test_a_failed_limit_keeps_its_recording(tmp_path, monkeypatch):
    """The author of a slow pass sees its device accesses."""
    files = {"REPORTS": "reports", "ROTATION": "rotation", "IMAGE": "image", "RECORDINGS": "runs"}
    for name, value in files.items():
        monkeypatch.setattr(rv32_runs, name, tmp_path / value)
    (tmp_path / "rotation").write_text("4")
    (tmp_path / "runs/a").mkdir(parents=True)
    (tmp_path / "runs/a/registers.jsonl").write_text("the run")
    monkeypatch.setattr(rv32_runs, "Image", lambda _: None)
    monkeypatch.setattr(rv32_runs, "record", lambda _: {"a": ""})
    monkeypatch.setattr(rv32_runs, "repeat", lambda _image, _name: ("", [command()]))
    results = rv32_runs.run(["a"])
    assert [result.state for result in results] == [State.PASS, State.FAIL]
    assert (tmp_path / "reports/a/registers.jsonl").read_text() == "the run"
