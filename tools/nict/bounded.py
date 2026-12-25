"""The job `cbmc`: the bounded checks of tests/cbmc, on the firmware and on samples.

A sample is a function of tests/cbmc/samples, correct or with one known fault. So each
run also shows that the checks still find what they are for. CI shares the checks among
the jobs `cbmc-<n>` of ci/jobs.txt, which leave out the firmware of a stage that is not
closed (AUT-48)."""

import json
import os
import re
import subprocess
import time
from collections.abc import Iterable, Sequence
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass, replace
from fnmatch import fnmatchcase
from pathlib import Path

from nict import tables, tidy, trace
from nict.results import InfrastructureError, Result, State

JOB = "cbmc"
PART = re.compile(r"cbmc-\d+")
CHECKS = Path("tests/cbmc")
SAMPLES = CHECKS / "samples/units.c"
# No loop of these functions runs more than 312 times. If one does, the check fails.
UNWIND = 313
LIMIT_SECONDS = 300
MISSING = "no body for callee "

STATUS = "the status follows the rule table"
WORD = "the word holds what the command leaves there"


@dataclass(frozen=True, slots=True, kw_only=True)
class Target:
    """One function, and for `settings_edit` one kind of command."""

    file: str
    function: str
    stage: int
    command: int | None = None


@dataclass(frozen=True, slots=True, kw_only=True)
class Check:
    name: str
    target: Target
    # None: the firmware. Otherwise the fault of the samples.
    fault: str | None = None
    # How the text of the only thing that fails begins, or nothing if all holds.
    fails: str = ""


def edit(command: int) -> Target:
    return Target(file="edit.c", function="settings_edit", stage=2, command=command)


TARGETS = {
    "length": Target(file="length.c", function="ctrl_mac_table_fits", stage=2),
    "validate": Target(file="validate.c", function="ctrl_validate", stage=2),
    "edit.promisc": edit(0x0000),
    "edit.allmulti": edit(0x0001),
    "edit.mac_addr_set": edit(0x0101),
    "edit.vlan_add": edit(0x0200),
    "edit.vlan_del": edit(0x0201),
    "edit.vq_pairs_set": edit(0x0400),
    "edit.rss_config": edit(0x0401),
    "edit.coal_tx_set": edit(0x0600),
    "edit.coal_rx_set": edit(0x0601),
}

# Fault, target, what has to fail.
FAULTS = (
    ("LENGTH_IN_32_BITS", "length", "the length is exact"),
    ("LENGTH_WITHOUT_COUNTS", "length", "the length is exact"),
    ("LENGTH_IN_32_BITS", "validate", STATUS),
    ("LARGEST_TX_LIMITS_ENTRIES", "validate", STATUS),
    ("MASK_IN_16_BITS", "validate", STATUS),
    ("ENTRY_CUT_TO_8_BITS", "validate", STATUS),
    ("TRUNCATED_WITHOUT_FEATURE", "validate", STATUS),
    ("CONTROL_QUEUE_NOT_CHECKED", "validate", STATUS),
    ("STALE_SECOND_COUNT", "validate", STATUS),
    ("READS_BEHIND_COPY", "validate", "dereference failure: pointer outside object bounds"),
    ("ONE_ROUND_TOO_MANY", "edit.allmulti", "unwinding assertion loop 0"),
    ("WHOLE_MODE_WORD", "edit.promisc", WORD),
    ("ADDRESS_FROM_HIGHEST_BYTE", "edit.mac_addr_set", WORD),
    ("VLAN_WORD_REPLACED", "edit.vlan_add", WORD),
    ("VLAN_ADDED_AGAIN", "edit.vlan_del", WORD),
    ("RSS_STAYS_ON", "edit.vq_pairs_set", WORD),
    ("RSS_TURNS_ON_WITHOUT_TYPES", "edit.rss_config", WORD),
    ("KEY_AT_FIXED_PLACE", "edit.rss_config", WORD),
    ("ALL_PAIRS_OF_WINDOW", "edit.coal_tx_set", "a write stays inside the listed words"),
    ("OTHER_DIRECTION", "edit.coal_rx_set", WORD),
)


def every_check() -> list[Check]:
    sound = [
        Check(name=f"sample.{name}", target=target, fault="SOUND")
        for name, target in TARGETS.items()
    ]
    faulty = [
        Check(name=f"sample.{name}.{fault}", target=TARGETS[name], fault=fault, fails=fails)
        for fault, name, fails in FAULTS
    ]
    return [*(Check(name=name, target=target) for name, target in TARGETS.items()), *sound, *faulty]


def checks_of(name: str, selection: Sequence[str], jobs: Sequence[str]) -> list[Check]:
    """`cbmc` runs all checks, `cbmc-<n>` its share of those that must pass by now."""
    checks = every_check()
    if PART.fullmatch(name):
        checks = [
            check
            for check in checks
            if check.fault is not None or check.target.stage <= trace.LAST_CLOSED_STAGE
        ]
        own = tidy.share([check.name for check in checks], name, jobs)
        checks = [check for check in checks if check.name in own]
    unknown = [
        pattern
        for pattern in selection
        if not any(fnmatchcase(check.name, pattern) for check in checks)
    ]
    if unknown or not checks:
        raise InfrastructureError(f"{name} has no such check: {', '.join(unknown) or 'none'}")
    return [
        check
        for check in checks
        if not selection or any(fnmatchcase(check.name, pattern) for pattern in selection)
    ]


def command_of(check: Check, sources: Iterable[Path]) -> list[str]:
    target = check.target
    defines = [] if target.command is None else [f"-DCOMMAND={target.command:#06x}"]
    if check.fault is not None:
        defines.append(f"-DFAULT={check.fault}")
    # The checks for bounds, pointers, shifts and signed overflow are on by default.
    options = ["--unwind", str(UNWIND), "--unwinding-assertions", "--json-ui"]
    files = [str(path) for path in (CHECKS / target.file, *sources)]
    return ["cbmc", "--c23", "-I", ".", *defines, "--function", "check", *options, *files]


def verdict(check: Check, output: str) -> tuple[State, str]:
    """Reads the report of CBMC. Only a complete one gives a verdict."""
    try:
        messages = json.loads(output)
    except json.JSONDecodeError:
        return State.ERROR, "CBMC wrote no complete report"
    properties = [item for message in messages for item in message.get("result", [])]
    if not properties or not any("cProverStatus" in message for message in messages):
        problems = [m["messageText"] for m in messages if m.get("messageType") == "ERROR"]
        return State.ERROR, f"CBMC gives no result: {' '.join(problems)}"
    texts = [item["description"] for item in properties]
    open_ones = [item for item in properties if item["status"] != "SUCCESS"]
    # After an invalid access CBMC says UNKNOWN about what follows on the same path.
    certain = [item for item in open_ones if item["status"] == "FAILURE"]
    failed = sorted({item["description"] for item in certain or open_ones})
    if f"{MISSING}{check.target.function}" in texts:
        return State.ERROR, f"NOT_RUN: {check.target.function} does not exist yet"
    if missing := [text for text in failed if text.startswith(MISSING)]:
        return State.ERROR, "; ".join(missing)
    if not check.fails:
        return (State.FAIL, "; ".join(failed)) if failed else (State.PASS, "")
    if failed and all(text.startswith(check.fails) for text in failed):
        return State.PASS, ""
    return State.FAIL, f"expected to fail: {check.fails}. Failed: {'; '.join(failed) or 'nothing'}"


def run_check(check: Check, sources: Sequence[Path]) -> Result:
    started = time.monotonic()
    try:
        finished = subprocess.run(
            command_of(check, sources),
            capture_output=True,
            text=True,
            check=False,
            timeout=LIMIT_SECONDS,
        )
    except subprocess.TimeoutExpired:
        reason = f"no result within {LIMIT_SECONDS} s"
        return Result(test=check.name, state=State.ERROR, reason=reason)
    state, reason = verdict(check, finished.stdout)
    result = Result(test=check.name, state=state, reason=reason)
    if state is State.ERROR:
        return result
    return replace(result, note=f"{check.name}: {time.monotonic() - started:.0f} s")


def run_bounded(name: str, selection: Sequence[str]) -> list[Result]:
    checks = checks_of(name, selection, tables.listed_jobs())
    firmware = sorted(Path("firmware").glob("*.c"))
    # CBMC uses one CPU.
    with ThreadPoolExecutor(max_workers=os.process_cpu_count() or 1) as pool:
        return list(
            pool.map(
                lambda check: run_check(check, firmware if check.fault is None else [SAMPLES]),
                checks,
            )
        )
