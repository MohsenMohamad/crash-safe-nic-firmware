"""W-VHU-17: a new call descriptor is signalled once (VHU-09). The test is the front-end at
the socket of the device process."""

import contextlib
import os
import select

import pytest

from nict import deadlines
from nict.front_end import FrontEnd
from nict.nic import SOCKET, NicProcess

QUEUE = 1
# The expected signal comes within the first time, and a wrong one within the second.
EXPECTED = 1 * deadlines.STEP / 10
QUIET = 0.1


@pytest.fixture
def front_end(device, tmp_path):
    nic = NicProcess(device, tmp_path)
    try:
        nic.wait_until_ready()
        with FrontEnd(tmp_path / SOCKET) as connection:
            yield connection
        nic.check_alive()
    finally:
        nic.stop()


def is_signalled(event, seconds):
    return bool(select.select([event], [], [], seconds)[0])


def count(event):
    """How often a descriptor was signalled since the last look."""
    with contextlib.suppress(BlockingIOError):
        return os.eventfd_read(event)
    return 0


def test_a_new_descriptor(front_end):
    first, second = front_end.event(), front_end.event()
    front_end.start_queue(QUEUE, first)
    front_end.enable(QUEUE)
    assert not is_signalled(first, QUIET), "nothing has changed yet"
    front_end.set_call(QUEUE, second)
    assert is_signalled(second, EXPECTED), "the new descriptor"
    assert not is_signalled(first, QUIET), "the old descriptor"
    assert count(second) == 1, "signals at the new descriptor"


def test_neighbor_of_a_queue_that_is_off(front_end):
    first, second = front_end.event(), front_end.event()
    front_end.start_queue(QUEUE, first)
    front_end.set_call(QUEUE, second)
    assert not is_signalled(second, QUIET), "the new descriptor"
    assert count(first) == 0, "the old descriptor"
