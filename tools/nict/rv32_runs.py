"""The part of the job rv32 that runs the image: records the native build, repeats every
recording on the image (CHK-DIFF), and measures the passes (CHK-COST, W-LOP-05). Images
with a planted fault show that a difference is found."""

import re
import shutil
import subprocess
from collections.abc import Sequence
from pathlib import Path

from nict import device_record, passes, timing
from nict.results import InfrastructureError, Result, State
from nict.rv32_image import ACCESSES, Image, ImageError, Player
from nict.timeline import CONTROL_COMMANDS

IMAGE = Path("build/rv32/firmware_image.elf")
RECORDINGS = Path("build/rv32/recordings")
REPORTS = Path("build/reports/rv32")

NATIVE = Path("build/gcc")
RECORDER = "rv32_recorder"
# host/checks/rotation.cmake writes the rule of LOP-02 that the firmware follows. LOP-04 is in
# force together with the rule of 4 (docs/plan.md, Computing time).
ROTATION = NATIVE / "firmware-rotation.txt"

PLANTED = Path("tests/rv32/planted")
PLANTED_BUILD = Path("build/rv32/planted")
# A short recording in which every event is served.
PLANTED_RECORDING = "watchdog"
# The native access and what the image with this fault does in its place.
FAULTS = {
    "address": r"32-bit write of HOST_STATUS .*\| image: 32-bit write of address 0x40000084 ",
    "extra": r"32-bit write of WDOG_FEED .*\| image: 32-bit write of HOST_STATUS ",
    "missing": r"32-bit write of HOST_STATUS .*\| image: 32-bit write of WDOG_FEED ",
    "order": r"32-bit write of TIMER_CMP .*\| image: 32-bit write of TIMER_ON ",
    "value": r"HOST_STATUS := 0x00000001 \| image: 32-bit write of HOST_STATUS := 0x00000000",
    "width": r"32-bit write of HOST_STATUS .*\| image: 16-bit write of HOST_STATUS ",
    "hang": r"1,000,000 instructions without a device access",
    "trap": r"the image stops with an exception",
    "wait": r"32-bit write of HOST_STATUS .*\| image: the image waits",
}


def run(selection: Sequence[str]) -> list[Result]:
    """Everything, or the named recordings alone."""
    shutil.rmtree(REPORTS, ignore_errors=True)
    recorded = record(selection)
    image = Image(IMAGE)
    results = []
    measured: list[passes.Pass] = []
    for name, violation in recorded.items():
        difference, found = repeat(image, name)
        measured += found
        # A native run that breaks a rule is no example, but its passes still have a cost.
        difference = violation or difference
        if difference:
            keep(name)
            difference += f" | repeat: ci/run.sh rv32 {name}"
        results.append(_verdict(f"rv32: accesses of {name}", difference))
    passes.write_reports(measured, REPORTS)
    enforced = ROTATION.read_text(encoding="utf-8") == "4"
    limits = timing.limit_results(measured, enforced=enforced)
    if any(result.state is State.FAIL for result in limits):
        for name in {over[0].recording for over in timing.over_limit(measured).values()}:
            keep(name)
    # A recording that failed has not shown all of its passes.
    if selection or any(result.state is State.FAIL for result in results):
        return [*results, *limits]
    return [*results, *limits, coverage(measured), timing.page_result(measured), *planted()]


def record(selection: Sequence[str]) -> dict[str, str]:
    """Builds the recorder and runs it. The names of the recordings, in their order, each
    with what a check found in the native run, or nothing."""
    # No old file may stand in for one that is not written.
    shutil.rmtree(RECORDINGS, ignore_errors=True)
    RECORDINGS.mkdir(parents=True)
    _checked("configure the native build", ["cmake", "--preset", "gcc"])
    _checked("build the recorder", ["cmake", "--build", "--preset", "gcc", "--target", RECORDER])
    program = NATIVE / "tests/rv32" / RECORDER
    printed = _checked("record", [str(program), str(RECORDINGS), *selection], good=(0, 1))
    recorded = dict(line.partition("\t")[::2] for line in printed.splitlines())
    if not recorded:
        raise InfrastructureError("there are no recordings")
    return recorded


def repeat(image: Image, name: str) -> tuple[str, list[passes.Pass]]:
    """Repeats one recording. Returns the first difference, or nothing, and the passes. A
    damaged recording has shown nothing, so it is no better than a difference."""
    record = device_record.read(recording_of(name))
    problems = list(record.problems)
    if not any(entry.kind in ACCESSES for entry in record.entries):
        problems.append("the recording has no device access")
    if problems:
        return "; ".join(problems), []
    try:
        return "", Player(image, name, record.entries).run()
    except ImageError as difference:
        return f"CHK-DIFF | {difference}", []


def recording_of(name: str) -> Path:
    return RECORDINGS / name / "registers.jsonl"


def keep(name: str) -> None:
    """The files of a failure go to the reports, which CI keeps."""
    directory = REPORTS / name
    directory.mkdir(parents=True, exist_ok=True)
    for file in (IMAGE, recording_of(name)):
        if file.exists():
            shutil.copy(file, directory)


def coverage(measured: Sequence[passes.Pass]) -> Result:
    """The recordings must reach everything that the image can do."""
    seen = {entry.handler for entry in measured}
    missing = [name for name in passes.HANDLERS if name not in seen]
    # The first and the last part of `VLAN_ADD, 4 bytes, status 0`.
    ends = {(entry.input.split(", ")[0], entry.input.split(", ")[-1]) for entry in measured}
    wanted = [(name, status) for name in CONTROL_COMMANDS.values() for status in (0, 1)]
    missing += [
        f"{name} with status {status}"
        for name, status in [*wanted, (passes.UNKNOWN_COMMAND, 1)]
        if (name, f"status {status}") not in ends
    ]
    if all(entry.start == 1 for entry in measured):
        missing.append("CPU restart")
    longest = passes.longest(measured)
    lines = [
        f"  - {name}: {(top := longest[name]['cost']).cost / 100:.2f} µs, "
        f"{top.instructions:,} instructions, {top.accesses} accesses. "
        f"{', '.join(filter(None, (top.input, top.recording)))}"
        for name in passes.HANDLERS
        if name in longest
    ]
    return Result(
        test="rv32: handlers and commands",
        state=State.ERROR if missing else State.PASS,
        reason=f"never recorded: {', '.join(missing)}" if missing else "",
        note="\n".join([f"Longest of {len(measured):,} passes:", *lines]),
    )


def planted() -> list[Result]:
    """Each image with a fault must fail, and for the reason of its fault."""
    build = ["cmake", "--build", str(PLANTED_BUILD)]
    configure = ["cmake", "-G", "Ninja", "-S", str(PLANTED), "-B", str(PLANTED_BUILD)]
    _checked("configure the planted faults", configure)
    _checked("build the planted faults", build)
    results = []
    for name, expected in FAULTS.items():
        image = Image(PLANTED_BUILD / f"{name}.elf")
        difference, _ = repeat(image, PLANTED_RECORDING)
        caught = re.search(expected, difference)
        problem = "" if caught else f"not found as planted: {difference or 'no difference'}"
        results.append(_verdict(f"rv32: planted {name}", problem))
    return results


def _verdict(test: str, problem: str) -> Result:
    return Result(test=test, state=State.FAIL if problem else State.PASS, reason=problem)


def _checked(step: str, command: Sequence[str], good: Sequence[int] = (0,)) -> str:
    done = subprocess.run(
        command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, check=False
    )
    if done.returncode not in good:
        print(done.stdout)
        raise InfrastructureError(f"cannot {step}: exit code {done.returncode}")
    return done.stdout
