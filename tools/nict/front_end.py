"""The front-end of a vhost-user connection, as far as a test of one queue needs it.
The numbers are those of the protocol document of QEMU 10.2.1."""

import enum
import mmap
import os
import socket
import struct
from pathlib import Path
from types import TracebackType
from typing import Self

from nict import deadlines

VERSION = 1
REPLY = 0x4
NEED_REPLY = 0x8
HEADER = struct.Struct("<III")
PROTOCOL_FEATURES = 1 << 30
VERSION_1 = 1 << 32
REPLY_ACK = 1 << 3

RING_SIZE = 256
MEMORY_SIZE = 0x10000
USER_BASE = 0x7F00_0000_0000
# Offsets of the three areas of a ring in the memory of the test.
DESCRIPTORS, AVAILABLE, USED = 0x0, 0x1000, 0x2000


class Request(enum.IntEnum):
    GET_FEATURES = 1
    SET_FEATURES = 2
    SET_OWNER = 3
    SET_MEM_TABLE = 5
    SET_VRING_NUM = 8
    SET_VRING_ADDR = 9
    SET_VRING_BASE = 10
    SET_VRING_KICK = 12
    SET_VRING_CALL = 13
    GET_PROTOCOL_FEATURES = 15
    SET_PROTOCOL_FEATURES = 16
    SET_VRING_ENABLE = 18


class FrontEnd:
    """Connects to a device, and gives it empty rings. The device has handled a request
    when the call returns."""

    def __init__(self, path: Path) -> None:
        self._path = path
        self._files: list[int] = []

    def __enter__(self) -> Self:
        self._socket = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self._socket.settimeout(deadlines.STEP)
        # The path of a socket is short, and the directory of a test is not.
        directory = os.open(self._path.parent, os.O_RDONLY | os.O_DIRECTORY)
        self._files.append(directory)
        self._socket.connect(f"/proc/self/fd/{directory}/{self._path.name}")
        self._negotiate()
        return self

    def __exit__(
        self,
        kind: type[BaseException] | None,
        error: BaseException | None,
        trace: TracebackType | None,
    ) -> None:
        self._socket.close()
        for file in self._files:
            os.close(file)
        self._files.clear()

    def event(self) -> int:
        """A descriptor that lives as long as the connection."""
        self._files.append(os.eventfd(0, os.EFD_CLOEXEC | os.EFD_NONBLOCK))
        return self._files[-1]

    def start_queue(self, queue: int, call: int) -> None:
        """All of a start except the enable."""
        self.set(Request.SET_VRING_NUM, struct.pack("<II", queue, RING_SIZE))
        areas = [USER_BASE + offset for offset in (DESCRIPTORS, USED, AVAILABLE)]
        self.set(Request.SET_VRING_ADDR, struct.pack("<IIQQQQ", queue, 0, *areas, 0))
        self.set(Request.SET_VRING_BASE, struct.pack("<II", queue, 0))
        self.set(Request.SET_VRING_KICK, struct.pack("<Q", queue), self.event())
        self.set_call(queue, call)

    def set_call(self, queue: int, call: int) -> None:
        self.set(Request.SET_VRING_CALL, struct.pack("<Q", queue), call)

    def enable(self, queue: int) -> None:
        self.set(Request.SET_VRING_ENABLE, struct.pack("<II", queue, 1))

    def set(self, request: Request, payload: bytes, *files: int) -> None:
        self._send(request, NEED_REPLY, payload, files)
        [code] = struct.unpack("<Q", self._receive(request))
        assert code == 0, f"{request.name}: the device answers {code}"

    def get(self, request: Request) -> int:
        self._send(request, 0, b"")
        [value] = struct.unpack("<Q", self._receive(request))
        return int(value)

    def _negotiate(self) -> None:
        features = self.get(Request.GET_FEATURES)
        assert features & PROTOCOL_FEATURES, f"no protocol features in {features:#x}"
        offered = self.get(Request.GET_PROTOCOL_FEATURES)
        assert offered & REPLY_ACK, f"no REPLY_ACK in {offered:#x}"
        self._send(Request.SET_PROTOCOL_FEATURES, 0, struct.pack("<Q", REPLY_ACK))
        self.set(Request.SET_OWNER, b"")
        # All that the device offers, as Linux 6.8 takes it.
        self.set(Request.SET_FEATURES, struct.pack("<Q", features))
        memory = os.memfd_create("guest", os.MFD_CLOEXEC)
        self._files.append(memory)
        os.ftruncate(memory, MEMORY_SIZE)
        with mmap.mmap(memory, MEMORY_SIZE) as pages:
            pages[:] = bytes(MEMORY_SIZE)
        table = struct.pack("<IIQQQQ", 1, 0, 0, MEMORY_SIZE, USER_BASE, 0)
        self.set(Request.SET_MEM_TABLE, table, memory)

    def _send(
        self, request: Request, flags: int, payload: bytes, files: tuple[int, ...] = ()
    ) -> None:
        message = HEADER.pack(request, VERSION | flags, len(payload)) + payload
        sent = socket.send_fds(self._socket, [message], files)
        assert sent == len(message), f"{request.name}: {sent} bytes sent"

    def _receive(self, request: Request) -> bytes:
        number, flags, size = HEADER.unpack(self._read(HEADER.size))
        assert (number, flags) == (request, VERSION | REPLY), (
            f"{request.name}: the answer has number {number} and flags {flags:#x}"
        )
        return self._read(size)

    def _read(self, size: int) -> bytes:
        data = b""
        while len(data) < size:
            part = self._socket.recv(size - len(data))
            assert part, "the device closed the connection"
            data += part
        return data
