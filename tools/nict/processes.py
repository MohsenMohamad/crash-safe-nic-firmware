"""Process groups that end completely (AUT-13, AUT-22)."""

import contextlib
import os
import signal
import subprocess
import time
from collections.abc import Sequence
from pathlib import Path

from nict import deadlines


class ProcessGroup:
    """A program with everything that it starts. Its output goes to one file."""

    def __init__(
        self,
        command: Sequence[str | Path],
        directory: Path,
        log: str,
        *,
        pass_fds: Sequence[int] = (),
    ) -> None:
        with (directory / log).open("wb") as output:
            self._process = subprocess.Popen(
                command,
                cwd=directory,
                stdin=subprocess.DEVNULL,
                stdout=output,
                stderr=subprocess.STDOUT,
                pass_fds=pass_fds,
                start_new_session=True,
            )

    @property
    def pid(self) -> int:
        return self._process.pid

    @property
    def exit_code(self) -> int | None:
        return self._process.poll()

    def is_running(self) -> bool:
        """True while any process of the group is left."""
        self._process.poll()
        try:
            os.killpg(self.pid, 0)
        except ProcessLookupError:
            return False
        return True

    def signal(self, number: signal.Signals) -> None:
        with contextlib.suppress(ProcessLookupError):
            os.killpg(self.pid, number)

    def stop(self) -> None:
        self.signal(signal.SIGTERM)
        if not self._wait_until_gone():
            self.signal(signal.SIGKILL)
            if not self._wait_until_gone():
                raise RuntimeError(f"process group {self.pid} survives SIGKILL")

    def _wait_until_gone(self) -> bool:
        end = time.monotonic() + deadlines.TERMINATION
        while self.is_running():
            if time.monotonic() > end:
                return False
            time.sleep(0.01)
        return True
