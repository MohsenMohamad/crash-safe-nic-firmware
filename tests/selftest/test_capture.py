"""The judge of a packet capture accepts what Linux sends and finds each fault."""

import struct
from pathlib import Path

import pytest

from nict import capture

GUEST = bytes.fromhex("024e49430001")
PEER = bytes.fromhex("020000000002")
SIZE = 40
START_NS = 25_000_000


def ethernet(kind, body, *, to=PEER, source=GUEST):
    return to + source + bytes.fromhex(kind) + body


def with_checksum(data, place):
    value = capture.checksum(data)
    return data[:place] + value.to_bytes(2) + data[place + 2 :]


def ipv4(protocol, message, *, options=b""):
    length = 20 + len(options)
    header = struct.pack(
        ">BBHHHBBH", 0x40 | length // 4, 0, length + len(message), 1, 0x4000, 64, protocol, 0
    )
    header += bytes([10, 0, 0, 1, 10, 0, 0, 2]) + options
    return ethernet("0800", with_checksum(header, 10) + message)


def echo(kind, sequence, *, identifier=7, payload=None):
    text = bytes(range(SIZE)) if payload is None else payload
    return ipv4(1, with_checksum(struct.pack(">BBHHH", kind, 0, 0, identifier, sequence) + text, 2))


# What a Linux guest sends besides the pings, before, between and behind them.
ARP = ethernet("0806", bytes.fromhex("0001080006040001") + GUEST + bytes([10, 0, 0, 1]) + bytes(10))
MLD = ethernet(
    "86dd",
    bytes.fromhex("6000000000240001")
    + bytes(32)
    + bytes.fromhex("3a000502000001008f00")
    + bytes(26),
    to=bytes.fromhex("333300000016"),
)
NEIGHBOR = ethernet("86dd", bytes.fromhex("6000000000203aff") + bytes(32) + b"\x87" + bytes(31))
IGMP = ipv4(2, bytes.fromhex("2200f9fe00000000"), options=bytes.fromhex("94040000"))
UNREACHABLE = ipv4(1, with_checksum(bytes([3, 1, 0, 0]) + bytes(32), 2))
SHORT = ethernet("0800", b"")


def right_frames():
    pings = [(8, 0), (0, 0), (8, 1), (8, 2), (0, 1), (0, 2)]
    first, second, *rest = [echo(kind, sequence) for kind, sequence in pings]
    return [MLD, ARP, first, NEIGHBOR, second, IGMP, UNREACHABLE, *rest, SHORT, MLD]


def record(time_ns, frame):
    seconds, nanoseconds = divmod(time_ns, 1_000_000_000)
    return struct.pack("<IIII", seconds, nanoseconds, len(frame), len(frame)) + frame


def capture_of(frames):
    # The first two frames have the same time, and the eighth one is in the next second.
    times = [START_NS + max(0, i - 1) * 165_000_000 for i in range(len(frames))]
    return capture.FILE_HEADER + b"".join(
        record(time_ns, frame) for time_ns, frame in zip(times, frames, strict=True)
    )


def requests(count=3):
    return [{"identifier": 7, "sequence": i, "delivered": True} for i in range(count)]


def judge(directory: Path, data, recorded=None):
    file = directory / "wire.pcap"
    file.write_bytes(data)
    return capture.problems(file, requests() if recorded is None else recorded, SIZE)


def test_the_example_of_the_document():
    data = bytes.fromhex(
        "4d 3c b2 a1 02 00 04 00 00 00 00 00 00 00 00 00 ff ff 00 00 01 00 00 00"
        "00 00 00 00 40 78 7d 01 3c 00 00 00 3c 00 00 00"
    )
    assert capture.read(data + bytes(60)) == [capture.Frame(25_000_000, bytes(60))]


def test_the_checksum_of_rfc_1071():
    assert capture.checksum(bytes.fromhex("0001f203f4f5f6f7")) == 0xFFFF - 0xDDF2


def test_a_right_capture_has_no_problem(tmp_path):
    assert judge(tmp_path, capture_of(right_frames())) == []
    assert len(capture.read(capture_of(right_frames()))) == 13


def test_no_file(tmp_path):
    assert "wire.pcap" in capture.problems(tmp_path / "wire.pcap", requests(), SIZE)[0]


@pytest.mark.parametrize(
    ("place", "new", "problem"),
    [
        (0, "d4c3b2a1", "file header d4 c3 b2 a1"),
        (20, "65", "file header"),
        # Behind the header of the file, the first record.
        (24 + 4, "00ca9a3b", "record 0: 1000000000 ns in a second"),
        (24 + 8, "00", "record 0: lengths 0 and "),
        (24 + 12, "00", "record 0: lengths "),
        (24, "01", "record 1: 25000000 ns, behind 1025000000 ns"),
    ],
)
def test_a_wrong_header_is_found(tmp_path, place, new, problem):
    data = bytearray(capture_of(right_frames()))
    changed = bytes.fromhex(new)
    data[place : place + len(changed)] = changed
    (found,) = judge(tmp_path, bytes(data))
    assert found.startswith(problem)


@pytest.mark.parametrize(
    ("left", "problem"), [(1, "the file ends in the frame"), (len(MLD) + 1, "ends in its header")]
)
def test_a_file_that_was_cut_is_found(tmp_path, left, problem):
    (found,) = judge(tmp_path, capture_of(right_frames())[:-left])
    assert problem in found


@pytest.mark.parametrize("length", [13, 65_536])
def test_a_frame_of_a_wrong_length_is_found(tmp_path, length):
    (found,) = judge(tmp_path, capture_of([bytes(length)]))
    assert found == f"record 0: lengths {length} and {length}"


def test_the_longest_and_the_shortest_frame():
    assert len(capture.read(capture_of([bytes(65_535), bytes(14)]))) == 2


REQUEST_1 = right_frames().index(echo(8, 1))
REPLY_1 = right_frames().index(echo(0, 1))


@pytest.mark.parametrize(
    ("place", "frames", "problem"),
    [
        (REQUEST_1, [], ["echo requests: [0, 2]", "reply 1: no request before it"]),
        (REQUEST_1, [echo(8, 1)] * 2, ["echo requests: [0, 1, 1, 2]"]),
        (REPLY_1, [], ["request 1: no reply"]),
        (REPLY_1, [echo(0, 1)] * 2, ["reply 1: no request before it"]),
        (
            REPLY_1,
            [echo(0, 1, payload=bytes(SIZE))],
            ["reply 1: other bytes than the request"],
        ),
        (
            REPLY_1,
            [echo(0, 1, identifier=8)],
            ["reply 1: no request before it", "request 1: no reply"],
        ),
        (REPLY_1, [echo(0, 1)[:-1] + b"\0"], ["reply 1: wrong checksum", "reply 1: other bytes"]),
        (REPLY_1, [echo(0, 1)[:20] + b"\7" + echo(0, 1)[21:]], ["reply 1: wrong checksum"]),
        (
            REPLY_1,
            [echo(0, 1, payload=bytes(range(SIZE - 1)))],
            [f"reply 1: {SIZE - 1} bytes", "reply 1: other bytes"],
        ),
    ],
)
def test_a_wrong_echo_is_found(tmp_path, place, frames, problem):
    all_ = right_frames()
    all_[place : place + 1] = frames
    found = judge(tmp_path, capture_of(all_))
    assert len(found) == len(problem)
    for each, expected in zip(found, problem, strict=True):
        assert each.startswith(expected)


def test_a_reply_before_its_request_is_found(tmp_path):
    frames = right_frames()
    frames[REQUEST_1], frames[REPLY_1] = frames[REPLY_1], frames[REQUEST_1]
    found = judge(tmp_path, capture_of(frames))
    assert "reply 1: no request before it" in found


def test_the_record_decides_which_requests_there_are(tmp_path):
    data = capture_of(right_frames())
    assert judge(tmp_path, data, requests(2)) == ["echo requests: [0, 1, 2]"]
    other = [each | {"identifier": 8} for each in requests()]
    assert judge(tmp_path, data, other) == ["echo requests: [0, 1, 2]"]


def test_two_frames_of_one_time_in_any_order(tmp_path):
    frames = right_frames()
    frames[0], frames[1] = frames[1], frames[0]
    assert judge(tmp_path, capture_of(frames)) == []
