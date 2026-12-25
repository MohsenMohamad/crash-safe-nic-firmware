"""The host side of the guest agent, against a scripted agent. The states follow
the deadlines of docs/automation.md: a silent agent is an ERROR, an agent that is
alive while its command never ends is a FAIL."""

import socket
import threading
import time

import pytest

from nict.agent import AgentConnection, CommandTimeoutError, GuestLostError


@pytest.fixture
def pair():
    host, guest = socket.socketpair()
    with host, guest:
        yield AgentConnection(host, heartbeat=0.6), guest


def answer(guest, *parts, pause=0.0):
    """Sends the parts one after the other, as a slow serial line would."""

    def send():
        for part in parts:
            guest.sendall(part)
            time.sleep(pause)

    thread = threading.Thread(target=send)
    thread.start()
    return thread


def test_reply_in_small_pieces(pair):
    connection, guest = pair
    thread = answer(guest, b"al", b"ive\n1", b" 4 ", b"6\nab\n", b"1 0", pause=0.05)
    done = connection.run("x\ny", deadline=5)
    thread.join()
    assert (done.code, done.output) == (4, b"ab\n1 0")
    assert guest.recv(100) == b"1 3\nx\ny"


def test_silent_agent_is_lost(pair):
    connection, _ = pair
    with pytest.raises(GuestLostError, match="no sign of life"):
        connection.run("true", deadline=0.1)


def test_living_agent_whose_command_never_ends_is_a_failure(pair):
    connection, guest = pair
    thread = answer(guest, *[b"alive\n"] * 10, pause=0.1)
    with pytest.raises(CommandTimeoutError):
        connection.run("sleep 1000", deadline=0.5)
    thread.join()
    assert issubclass(CommandTimeoutError, AssertionError)


def test_closed_connection_is_lost(pair):
    connection, guest = pair
    guest.close()
    with pytest.raises(GuestLostError):
        connection.run("true", deadline=5)


@pytest.mark.parametrize(
    "reply",
    [b"2 0 0\n", b"1 0\n", b"1 0 -1\n", b"1 0 x\n", b"nict-agent ready\n", b"x" * 200],
    ids=["old-sequence", "short", "negative", "text", "restarted", "endless-line"],
)
def test_a_reply_out_of_step_is_lost(pair, reply):
    connection, guest = pair
    guest.sendall(reply)
    with pytest.raises(GuestLostError):
        connection.run("true", deadline=5)


def test_a_lost_agent_is_not_used_again(pair):
    connection, guest = pair
    guest.sendall(b"2 0 0\n")
    with pytest.raises(GuestLostError):
        connection.run("true", deadline=5)
    guest.sendall(b"2 0 0\n")
    with pytest.raises(GuestLostError, match="lost before"):
        connection.run("true", deadline=5)


def test_noise_before_the_greeting_is_skipped(pair):
    connection, guest = pair
    thread = answer(guest, b"\rnoise\nnict-ag", b"ent ready\n1 0 0\n", pause=0.05)
    connection.wait_until_ready(5)
    assert connection.run("true", deadline=5).code == 0
    thread.join()


def test_noise_alone_does_not_extend_the_boot_deadline(pair):
    connection, guest = pair
    thread = answer(guest, *[b"noise\n"] * 10, pause=0.1)
    started = time.monotonic()
    with pytest.raises(GuestLostError, match="boot deadline"):
        connection.wait_until_ready(0.3)
    assert time.monotonic() - started < 0.8
    thread.join()
