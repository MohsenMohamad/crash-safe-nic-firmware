"""The device process."""

import json
import time
from collections.abc import Callable, Sequence
from pathlib import Path
from typing import Any

from nict import deadlines
from nict.processes import ProcessGroup

SOCKET = "nic.sock"
RECORD = "nic.jsonl"

Record = dict[str, Any]


class NicCrashError(AssertionError):
    """The device process ended by itself. That is a failed check (AUT-32)."""


class NicProcess:
    """Runs in its directory from the start of the `with` block to its end. The
    files nic.jsonl and nic.log stay there."""

    def __init__(self, program: Path, directory: Path, options: Sequence[str] = ()) -> None:
        self._directory = directory
        command: list[str | Path] = [program.absolute(), SOCKET, RECORD, *options]
        self._group = ProcessGroup(command, directory, "nic.log")

    @property
    def group(self) -> ProcessGroup:
        return self._group

    def records(self, event: str) -> list[Record]:
        """What the device has recorded so far, in order."""
        path = self._directory / RECORD
        # The last line may still be incomplete.
        complete = path.read_text(encoding="utf-8").rpartition("\n")[0] if path.exists() else ""
        records = [json.loads(line) for line in complete.splitlines()]
        return [record for record in records if record["event"] == event]

    def wait_for(self, event: str, condition: Callable[[list[Record]], bool]) -> list[Record]:
        """The records of an event, once they meet the condition or the step
        deadline has passed. The caller checks them."""
        end = time.monotonic() + deadlines.STEP
        while not condition(found := self.records(event)) and time.monotonic() < end:
            self.check_alive()
            time.sleep(0.01)
        return found

    def wait_until_ready(self) -> None:
        if not self.wait_for("listening", bool):
            raise NicCrashError("the device does not listen on its socket")

    def check_alive(self) -> None:
        if (code := self._group.exit_code) is not None:
            raise NicCrashError(f"the device process ended with code {code}")

    def stop(self) -> None:
        """The device ends with code 0 when it is asked to. A crash that nobody
        has noticed yet, or a sanitizer report, shows here."""
        self._group.stop()
        if self._group.exit_code != 0:
            self.check_alive()


# All ten features of HIF-01.
OFFERED_FEATURES = 0x1020000100CF0020
VIRTQUEUES = 9
# Class and command. Class 1 also has MAC_TABLE_SET, which Linux sends with each link up.
MAC_ADDR_SET = (1, 1)


def smoke_problems(nic: NicProcess, pings: int) -> list[str]:
    """What the device has recorded otherwise than W-GST-07 expects it. The process must
    have ended, because it writes the totals of the queues at its end."""
    problems = _traffic_problems(nic, list(range(pings)))
    problems += [
        f"queue {record['queue']}: {record['fetched']} fetched, {record['returned']} returned"
        for record in nic.records("queue")
        if record["fetched"] != record["returned"]
    ]
    return problems


def reload_problems(nic: NicProcess, before: int, after: int, address: str) -> list[str]:
    """The same for the driver reload of W-RST-08, with so many pings before and after it.
    The guest sets the address once, and the new driver only reads it. The reset may discard a
    chain, but none may be missing."""
    problems = _traffic_problems(nic, [*range(before), *range(after)])
    bases = [record["value"] for record in nic.records("control_queue_base")]
    if bases != [0, 0]:
        problems.append(f"bases of the control queue: {bases}")
    if (ready := len(nic.records("driver_ready"))) != 2:
        problems.append(f"the driver was ready {ready} times")
    addresses = [
        record["data"]
        for record in nic.records("control")
        if (record["class"], record["command"]) == MAC_ADDR_SET
    ]
    if addresses != [address.replace(":", "")]:
        problems.append(f"new addresses: {addresses}")
    problems += [
        f"queue {record['queue']}: {record['fetched']} fetched, {record['returned']} returned, "
        f"{record['discarded']} discarded"
        for record in nic.records("queue")
        if record["fetched"] != record["returned"] + record["discarded"]
    ]
    return problems


def _traffic_problems(nic: NicProcess, sequences: list[int]) -> list[str]:
    problems = []
    accepted = [record["value"] for record in nic.records("features")]
    if accepted[-1:] != [OFFERED_FEATURES]:
        problems.append(f"features: {accepted}")
    requests = nic.records("echo_request")
    if [record["sequence"] for record in requests] != sequences:
        problems.append(f"echo requests: {[record['sequence'] for record in requests]}")
    if not all(record["delivered"] for record in requests):
        problems.append("an echo request without an answer")
    commands = nic.records("control")
    if not commands:
        problems.append("no control command")
    problems += [
        f"control command {record['class']} {record['command']}: status {record.get('status')}"
        for record in commands
        if record.get("status") != 0
    ]
    queues = [record["queue"] for record in nic.records("queue")]
    if queues != list(range(VIRTQUEUES)):
        problems.append(f"totals of queues {queues}")
    return problems
