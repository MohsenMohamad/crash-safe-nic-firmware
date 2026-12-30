"""The rows about the device process find what they are there for."""

import json
import shlex
import subprocess
import sys

import pytest

from nict import directed, jobs, nic
from nict.results import read_junit

CALL_DEVICE = jobs.ROOT / "tests/selftest/call_device.py"


def run_w_vhu_17(directory, defect):
    """The names of the tests that fail on a device with this defect."""
    program = directory / "device"
    command = shlex.join([sys.executable, str(CALL_DEVICE)])
    program.write_text(f'#!/bin/sh\nexec {command} "$@" {defect}\n')
    program.chmod(0o755)
    report = directory / "report.xml"
    row = directed.PROCESS["W-VHU-17"]
    pytest_run = [sys.executable, "-m", "pytest", "-n0", row, f"--device={program}"]
    subprocess.run(
        [*pytest_run, f"--basetemp={directory}/run", f"--junit-xml={report}"],
        cwd=jobs.ROOT,
        capture_output=True,
        check=False,
    )
    results = read_junit(report, classname=True)
    assert len(results) == 2
    return {result.test.rpartition("::")[2] for result in results if result.state != "PASS"}


@pytest.mark.parametrize(
    ("defect", "found_by"),
    [
        ("none", set()),
        ("never", {"test_a_new_descriptor"}),
        ("old", {"test_a_new_descriptor"}),
        ("twice", {"test_a_new_descriptor"}),
        ("off", {"test_a_new_descriptor", "test_neighbor_of_a_queue_that_is_off"}),
    ],
)
def test_w_vhu_17_finds_a_wrong_signal(tmp_path, defect, found_by):
    assert run_w_vhu_17(tmp_path, defect) == found_by


class RecordedRun(nic.NicProcess):
    """Only the record of a run that is over."""

    def __init__(self, directory, lines):
        self._directory = directory
        text = "".join(json.dumps(line) + "\n" for line in lines)
        (directory / nic.RECORD).write_text(text)


def smoke_record():
    requests = [
        {"event": "echo_request", "identifier": 7, "sequence": sequence, "delivered": True}
        for sequence in range(3)
    ]
    command = {"event": "control", "class": 0, "command": 0, "length": 1, "data": "00"}
    totals = [
        {"event": "queue", "queue": queue, "fetched": 4, "returned": 4, "discarded": 0}
        for queue in range(9)
    ]
    features = {"event": "features", "value": 0x1020000100CF0020}
    return [features, command | {"status": 0}, *requests, *totals]


ADDRESS = "02:11:22:33:44:55"


def reload_record():
    """Two pings, the reload, one ping. The driver sends its lists with each link up."""
    features = {"event": "features", "value": 0x1020000100CF0020}
    ready: list[dict[str, object]] = [
        features,
        {"event": "control_queue_base", "value": 0},
        {"event": "driver_ready"},
    ]
    command = {"event": "control", "class": 1, "status": 0}
    address = command | {"command": 1, "length": 6, "data": "021122334455"}
    lists = command | {"command": 0, "length": 14, "data": "0000000001000000333300000001"}
    requests = [
        {"event": "echo_request", "identifier": 7, "sequence": sequence, "delivered": True}
        for sequence in (0, 1, 0)
    ]
    totals = [
        {"event": "queue", "queue": queue, "fetched": 4, "returned": 3, "discarded": 1}
        for queue in range(9)
    ]
    # The driver says the same twice, and a test changes one of them.
    again = [dict(line) for line in [*ready, lists]]
    return [*ready, address, lists, *requests[:2], *again, requests[2], *totals]


def test_a_right_reload_has_no_problem(tmp_path):
    assert nic.reload_problems(RecordedRun(tmp_path, reload_record()), 2, 1, ADDRESS) == []


@pytest.mark.parametrize(
    ("line", "change", "problem"),
    [
        (1, {"value": 3}, "bases of the control queue: [3, 0]"),
        (2, {"event": "other"}, "the driver was ready 1 times"),
        (3, {"status": 1}, "control command 1 1: status 1"),
        (3, {"event": "other"}, "new addresses: []"),
        (3, {"data": "021122334400"}, "new addresses: ['021122334400']"),
        (
            10,
            {"command": 1, "data": "021122334455"},
            "new addresses: ['021122334455', '021122334455']",
        ),
        (11, {"sequence": 2}, "echo requests: [0, 1, 2]"),
        (12, {"discarded": 0}, "queue 0: 4 fetched, 3 returned, 0 discarded"),
        (12, {"event": "other"}, "totals of queues [1, 2, 3, 4, 5, 6, 7, 8]"),
    ],
)
def test_a_wrong_reload_is_found(tmp_path, line, change, problem):
    record = reload_record()
    record[line] |= change
    found = nic.reload_problems(RecordedRun(tmp_path, record), 2, 1, ADDRESS)
    assert any(each.startswith(problem) for each in found)


def test_a_right_smoke_test_has_no_problem(tmp_path):
    assert nic.smoke_problems(RecordedRun(tmp_path, smoke_record()), 3) == []


@pytest.mark.parametrize(
    ("line", "change", "problem"),
    [
        (0, {"value": 0x1020000100CF0000}, "features: [1161928708170121216]"),
        (1, {"status": 1}, "control command 0 0: status 1"),
        (1, {"status": None}, "control command 0 0: status None"),
        (1, {"event": "other"}, "no control command"),
        (3, {"sequence": 2}, "echo requests: [0, 2, 2]"),
        (3, {"delivered": False}, "an echo request without an answer"),
        (6, {"returned": 3}, "queue 1: 4 fetched, 3 returned"),
        (6, {"event": "other"}, "totals of queues [0, 2, 3, 4, 5, 6, 7, 8]"),
    ],
)
def test_a_wrong_smoke_test_is_found(tmp_path, line, change, problem):
    record = smoke_record()
    record[line] |= change
    assert nic.smoke_problems(RecordedRun(tmp_path, record), 3) == [problem]
