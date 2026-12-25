"""The host side of the guest agent.

The agent has a serial line of its own, so kernel messages cannot mix with it.
The host sends one command at a time:

    <sequence> <length>\\n<command>

While the command runs, the agent sends `alive` once a second. Then it sends

    <sequence> <exit code> <length>\\n<output>

The length says where the output ends, so no output can imitate a reply.
"""

import re
import socket
import time
from dataclasses import dataclass
from typing import NoReturn

from nict import deadlines
from nict.results import InfrastructureError

READY = b"nict-agent ready"
ALIVE = b"alive"
LONGEST_LINE = 64


class GuestLostError(InfrastructureError):
    """The guest or its agent is gone (AUT-32)."""


class CommandTimeoutError(AssertionError):
    """The command did not end in time, although the agent is alive."""


@dataclass(frozen=True, slots=True, kw_only=True)
class CommandResult:
    code: int
    output: bytes


class AgentConnection:
    def __init__(
        self, connection: socket.socket, *, heartbeat: float = deadlines.AGENT_HEARTBEAT
    ) -> None:
        self._socket = connection
        self._heartbeat = heartbeat
        self._buffer = bytearray()
        self._sequence = 0
        self._lost = False
        self._last_sign = time.monotonic()
        self._heard = False

    def wait_until_ready(self, deadline: float) -> None:
        """Whatever the serial line carries before the first greeting is not from
        the agent."""
        end = time.monotonic() + deadline
        while READY + b"\n" not in self._buffer:
            left = end - time.monotonic()
            if left <= 0 or not self._receive(left):
                self._lose("the agent did not start before the boot deadline")
        self._buffer = self._buffer.partition(READY + b"\n")[2]

    def run(self, command: str, *, deadline: float = deadlines.STEP) -> CommandResult:
        if self._lost:
            raise GuestLostError("the agent was lost before this command")
        self._sequence += 1
        content = command.encode()
        try:
            self._socket.sendall(f"{self._sequence} {len(content)}\n".encode() + content)
        except OSError as error:
            self._lose(f"cannot send to the agent: {error}")

        self._last_sign = time.monotonic()
        self._heard = False
        end = self._last_sign + deadline
        while (line := self._next_line(command, end)) == ALIVE:
            pass
        header = re.fullmatch(rb"(\d+) (\d+) (\d+)", line)
        if header is None or int(header[1]) != self._sequence:
            self._lose(f"expected reply {self._sequence}, got {line!r}")
        length = int(header[3])
        while len(self._buffer) < length:
            self._wait_for_bytes(command, end)
        output = bytes(self._buffer[:length])
        del self._buffer[:length]
        return CommandResult(code=int(header[2]), output=output)

    def _next_line(self, command: str, end: float) -> bytes:
        while b"\n" not in self._buffer:
            if len(self._buffer) > LONGEST_LINE:
                self._lose(f"no line, but {bytes(self._buffer[:LONGEST_LINE])!r}")
            self._wait_for_bytes(command, end)
        return self._take_line()

    def _take_line(self) -> bytes:
        line, _, rest = bytes(self._buffer).partition(b"\n")
        self._buffer[:] = rest
        return line

    def _wait_for_bytes(self, command: str, end: float) -> None:
        """A silence as long as the heartbeat limit is a lost guest. The end of
        the step decides only after a sign of life, so a guest that died at once
        is never taken for a slow command."""
        limit = self._last_sign + self._heartbeat
        if self._heard:
            limit = min(limit, end)
        received = self._receive(limit - time.monotonic())
        if self._heard and time.monotonic() >= end:
            self._lost = True
            raise CommandTimeoutError(f"the guest command did not end in time: {command}")
        if not received:
            self._lose("the agent gave no sign of life")

    def _receive(self, timeout: float) -> bool:
        """Returns False if nothing arrived in time."""
        self._socket.settimeout(max(timeout, 0.001))
        try:
            received = self._socket.recv(65536)
        except TimeoutError:
            return False
        except OSError as error:
            self._lose(f"the connection to the agent failed: {error}")
        if not received:
            self._lose("the guest closed the connection of its agent")
        self._buffer += received
        self._last_sign = time.monotonic()
        self._heard = True
        return True

    def _lose(self, reason: str) -> NoReturn:
        self._lost = True
        raise GuestLostError(reason)
