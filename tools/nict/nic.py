"""The device process."""

import json
import time
from collections.abc import Callable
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

    def __init__(self, program: Path, directory: Path) -> None:
        self._directory = directory
        self._group = ProcessGroup([program.absolute(), SOCKET, RECORD], directory, "nic.log")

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
