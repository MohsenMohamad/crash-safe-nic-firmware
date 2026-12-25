"""Shows that the gate of stage 0 can fail. Each fault is planted alone, runs
through the real job runner, and must be caught by its intended check. Beside it
runs the closest legal case, which must pass with the same fault in place."""

import os
import shutil
import subprocess
from pathlib import Path

import pytest

from nict import jobs
from nict.results import State, exit_code

GATE = "tests/guest/test_stage0_gate.py"
DEVICE = jobs.ROOT / "build/gcc/adapter/fixed_device"
IMAGE = jobs.ROOT / "build/guest"


def processes_in(directory):
    """The device and QEMU both run in the directory of their test."""
    found = []
    for process in Path("/proc").glob("[0-9]*"):
        try:
            if (process / "cwd").readlink().is_relative_to(directory):
                found.append((process / "cmdline").read_bytes())
        except OSError:
            continue  # it ended, or it is not ours
    return found


@pytest.fixture
def run_gate(tmp_path):
    """Runs tests of the gate with a device that is built from a patched copy of
    the sources. Returns the results and the directories that the run left."""

    def run(patch, tests):
        source = tmp_path / "source"
        parts = [
            str(path.parent.relative_to(jobs.ROOT))
            for pattern in ("*/CMakeLists.txt", "tests/*/CMakeLists.txt")
            for path in jobs.ROOT.glob(pattern)
        ]
        for name in (*parts, "CMakeLists.txt", "CMakePresets.json"):
            original, copy = jobs.ROOT / name, source / name
            copy.parent.mkdir(parents=True, exist_ok=True)
            (shutil.copytree if original.is_dir() else shutil.copy)(original, copy)
        for command in (
            ["git", "apply", jobs.ROOT / "tests/defects/stage0" / patch],
            ["cmake", "--preset", "gcc"],
            ["cmake", "--build", "--preset", "gcc", "--target", "fixed_device"],
        ):
            subprocess.run(command, cwd=source, check=True)
        evidence = tmp_path / "evidence"
        options = ["-n0", f"--basetemp={evidence}", "-o", "tmp_path_retention_policy=failed"]
        device = f"--device={source}/build/gcc/adapter/fixed_device"
        selection = [f"{GATE}::{test}" for test in tests]
        name = patch.removesuffix(".patch")
        results = jobs.run_pytest(name, [*options, device, *selection], jobs.ROOT)
        # pytest also makes links to the newest directories.
        return results, [path for path in evidence.iterdir() if not path.is_symlink()]

    return run


@pytest.mark.parametrize(
    ("patch", "intended", "check", "neighbor"),
    [
        (
            "drop-one-reply.patch",
            "test_pings[100]",
            "ping: replies in the guest",
            "test_pings[10]",
        ),
        (
            "lose-last-mac-byte.patch",
            "test_a_new_mac_address_arrives_as_command_1_1[02:11:22:33:44:55]",
            "MAC: bytes at the device",
            "test_a_new_mac_address_arrives_as_command_1_1[02:11:22:33:44:00]",
        ),
        (
            "silent-after-reload.patch",
            "test_traffic_after_a_driver_reload",
            "ping after the reload: requests at the device",
            "test_pings[100]",
        ),
    ],
)
def test_the_gate_catches_a_faulty_device(run_gate, patch, intended, check, neighbor):
    results, left = run_gate(patch, [intended, neighbor])
    caught, passed = results
    assert caught.test.endswith(f"::{intended}")
    assert (caught.state, exit_code(results)) == (State.FAIL, 1)
    assert check in caught.reason
    assert (passed.test.endswith(f"::{neighbor}"), passed.state) == (True, State.PASS)
    # Only the failed test leaves its files.
    assert len(left) == 1
    assert {"console.log", "qemu.log", "agent.log", "nic.jsonl", "nic.log"} <= {
        path.name for path in left[0].iterdir()
    }


PLANTED = """\
import signal, threading
from pathlib import Path
from nict.guest import GuestImage
from nict.testbed import Testbed

IMAGE = GuestImage(kernel=Path("{image}/vmlinuz"), initramfs=Path("{image}/guest.img"))

def test_planted(tmp_path):
    with Testbed(Path("{device}"), IMAGE, tmp_path) as testbed:
        guest, nic = testbed.guest, testbed.nic
        assert guest.run("echo alive").output == b"alive\\n"
        {fault}
"""
KILL_QEMU = "guest.qemu.signal(signal.SIGKILL)"


@pytest.mark.parametrize(
    ("fault", "state", "reason"),
    [
        pytest.param("pass", State.PASS, "", id="legal"),
        pytest.param(KILL_QEMU, State.ERROR, "agent", id="SLF-02-qemu-killed"),
        pytest.param(
            f"threading.Timer(1, lambda: {KILL_QEMU}).start(); guest.run('sleep 5')",
            State.ERROR,
            "the guest closed the connection of its agent",
            id="SLF-02-qemu-killed-during-a-command",
        ),
        pytest.param(
            f"{KILL_QEMU}; assert False, 'a check failed before'",
            State.FAIL,
            "a check failed before",
            id="AUT-32-already-failed",
        ),
        pytest.param(
            "nic.group.signal(signal.SIGABRT); guest.run('sleep 1')",
            State.FAIL,
            "the device process ended with code -6",
            id="SLF-03-device-aborts",
        ),
        pytest.param(
            "nic.group.signal(signal.SIGABRT)",
            State.FAIL,
            "the device process ended with code -6",
            id="SLF-03-device-aborts-at-the-end",
        ),
        pytest.param(
            "guest.run('echo c > /proc/sysrq-trigger')",
            State.FAIL,
            "the guest kernel panicked",
            id="guest-kernel-panics",
        ),
    ],
)
def test_the_verdict_after_a_loss(tmp_path, fault, state, reason):
    shutil.copy(jobs.ROOT / "pyproject.toml", tmp_path)
    planted = PLANTED.format(image=IMAGE, device=DEVICE, fault=fault)
    (tmp_path / "test_planted.py").write_text(planted)
    options = ["-n0", f"--basetemp={tmp_path}/evidence"]
    (result,) = jobs.run_pytest(f"planted-{os.getpid()}", options, tmp_path)
    assert result.state is state
    assert reason in result.reason
    assert processes_in(tmp_path) == []
