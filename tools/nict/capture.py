"""The packet capture of the device process: docs/automation.md, Packet capture."""

import struct
from dataclasses import dataclass
from pathlib import Path
from typing import Any

FILE_HEADER = bytes.fromhex("4d3cb2a1020004000000000000000000ffff000001000000")
RECORD_HEADER = struct.Struct("<IIII")
NS_PER_S = 1_000_000_000
SHORTEST = 14
LONGEST = 65_535

IPV4 = b"\x08\x00"
ICMP = 1
ECHO_REPLY = 0
ECHO_REQUEST = 8


class CaptureError(ValueError):
    """The file is no capture as the document describes it."""


@dataclass(frozen=True)
class Frame:
    time_ns: int
    data: bytes


@dataclass(frozen=True)
class Echo:
    """An ICMP echo request or reply. `whole` says that both checksums are right."""

    kind: int
    identifier: int
    sequence: int
    payload: bytes
    whole: bool


def read(data: bytes) -> list[Frame]:
    """Every frame of the file. The first thing that is wrong raises an error."""
    if data[: len(FILE_HEADER)] != FILE_HEADER:
        raise CaptureError(f"file header {data[: len(FILE_HEADER)].hex(' ')}")
    frames: list[Frame] = []
    place = len(FILE_HEADER)
    while place < len(data):
        name = f"record {len(frames)}"
        if len(data) - place < RECORD_HEADER.size:
            raise CaptureError(f"{name}: the file ends in its header")
        seconds, nanoseconds, kept, length = RECORD_HEADER.unpack_from(data, place)
        place += RECORD_HEADER.size
        if nanoseconds >= NS_PER_S:
            raise CaptureError(f"{name}: {nanoseconds} ns in a second")
        if kept != length or not SHORTEST <= length <= LONGEST:
            raise CaptureError(f"{name}: lengths {kept} and {length}")
        if len(data) - place < length:
            raise CaptureError(f"{name}: the file ends in the frame")
        time_ns = seconds * NS_PER_S + nanoseconds
        if frames and time_ns < frames[-1].time_ns:
            raise CaptureError(f"{name}: {time_ns} ns, behind {frames[-1].time_ns} ns")
        frames.append(Frame(time_ns, data[place : place + length]))
        place += length
    return frames


def checksum(data: bytes) -> int:
    """The Internet checksum (RFC 1071). 0 over a range that holds a right one."""
    padded = data + b"\0" * (len(data) % 2)
    total: int = sum(struct.unpack(f">{len(padded) // 2}H", padded))
    while total > 0xFFFF:
        total = (total & 0xFFFF) + (total >> 16)
    return ~total & 0xFFFF


def echo_of(frame: bytes) -> Echo | None:
    """Nothing for every other frame, such as ARP, IPv6 or a multicast report."""
    packet = frame[14:]
    if frame[12:14] != IPV4 or len(packet) < 20 or packet[9] != ICMP:
        return None
    header = (packet[0] & 0xF) * 4
    message = packet[header : int.from_bytes(packet[2:4])]
    if len(message) < 8 or message[0] not in (ECHO_REQUEST, ECHO_REPLY):
        return None
    identifier, sequence = struct.unpack_from(">HH", message, 4)
    whole = checksum(packet[:header]) == 0 and checksum(message) == 0
    return Echo(message[0], identifier, sequence, message[8:], whole)


def problems(file: Path, requests: list[dict[str, Any]], payload: int) -> list[str]:
    """What the capture shows otherwise than the records `echo_request` of the same run.
    Each request has so many bytes behind its header."""
    try:
        frames = read(file.read_bytes())
    except (CaptureError, OSError) as error:
        return [str(error)]
    found = []
    echoes = [echo for frame in frames if (echo := echo_of(frame.data))]
    sent = [echo for echo in echoes if echo.kind == ECHO_REQUEST]
    recorded = [(record["identifier"], record["sequence"]) for record in requests]
    if [(echo.identifier, echo.sequence) for echo in sent] != recorded:
        found.append(f"echo requests: {[echo.sequence for echo in sent]}")
    for echo in echoes:
        name = f"{'reply' if echo.kind == ECHO_REPLY else 'request'} {echo.sequence}"
        if not echo.whole:
            found.append(f"{name}: wrong checksum")
        if len(echo.payload) != payload:
            found.append(f"{name}: {len(echo.payload)} bytes")
    return found + _reply_problems(echoes)


def _reply_problems(echoes: list[Echo]) -> list[str]:
    """One reply behind each request, with the same bytes."""
    found = []
    open_: dict[tuple[int, int], bytes] = {}
    for echo in echoes:
        key = (echo.identifier, echo.sequence)
        if echo.kind == ECHO_REQUEST:
            open_[key] = echo.payload
        elif key not in open_:
            found.append(f"reply {echo.sequence}: no request before it")
        elif open_.pop(key) != echo.payload:
            found.append(f"reply {echo.sequence}: other bytes than the request")
    return found + [f"request {sequence}: no reply" for _, sequence in open_]
