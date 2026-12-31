"""`ci/run.sh directed` builds the device process and the guest image before these tests."""

import re
from pathlib import Path

import pytest

from nict.guest import GuestImage
from nict.testbed import Testbed


def pytest_addoption(parser):
    parser.addoption(
        "--device",
        type=Path,
        default=Path("build/candidate/adapter/nic_device"),
        help="the device process with the firmware",
    )
    parser.addoption(
        "--fixed-device",
        type=Path,
        default=Path("build/candidate/adapter/fixed_device"),
        help="the device process of stage 0, which has no firmware",
    )


@pytest.fixture
def device(request):
    return request.config.getoption("--device")


@pytest.fixture
def boot(tmp_path):
    """The guest with this device. Not started yet, so that a test sees every error of its
    `with` block."""

    def with_device(program, *options):
        built = Path("build/guest")
        image = GuestImage(kernel=built / "vmlinuz", initramfs=built / "guest.img")
        return Testbed(program, image, tmp_path, options)

    return with_device


FACTORY_MAC = "02:4e:49:43:00:01"
DEVICE = "/sys/bus/virtio/devices/virtio0"
PINGS = 100
PAYLOAD = 1400


def run(guest, command, *, deadline=10):
    done = guest.run(command, deadline=deadline)
    assert done.code == 0, f"{command}: exit {done.code}, {done.output!r}"
    return done.output.decode().strip()


def check_guest(guest):
    """What Linux sees of the card, before and after its traffic."""
    assert run(guest, f"readlink {DEVICE}/driver").endswith("/drivers/virtio_net")
    assert run(guest, "cat /sys/class/net/eth0/address") == FACTORY_MAC
    run(guest, "ip address add 10.0.0.1/24 dev eth0 && ip link set eth0 up")
    ping = run(guest, f"ping -c {PINGS} -i 0.02 -s {PAYLOAD} 10.0.0.2", deadline=30)
    lines = re.findall(rf"^{PAYLOAD + 8} bytes from 10\.0\.0\.2: seq=(\d+) ", ping, re.M)
    assert [int(sequence) for sequence in lines] == list(range(PINGS)), "answers in the guest"
    # 0 means no warning, no crash and no foreign module.
    assert run(guest, "cat /proc/sys/kernel/tainted") == "0"
    # The driver only writes a line if the device rejects a command or breaks a ring.
    complaints = [line for line in run(guest, "dmesg").splitlines() if "virtio" in line]
    assert [
        line for line in complaints if re.search("fail|issue|head|broken|error", line, re.I)
    ] == []


@pytest.fixture
def smoke_test(boot):
    """The run of W-GST-07 with this device. Returns the device process, which has ended, and
    what it has recorded of the pings."""

    def with_device(program, *options):
        testbed = boot(program, *options)
        with testbed:
            check_guest(testbed.guest)
            # The device records a request when it has left the card.
            requests = testbed.nic.wait_for("echo_request", lambda all_: len(all_) >= PINGS)
        return testbed.nic, requests

    return with_device
