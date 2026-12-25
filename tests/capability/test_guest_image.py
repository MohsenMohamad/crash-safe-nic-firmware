"""CAP-13: the guest image and its agent."""

import hashlib
import shutil
import subprocess
from pathlib import Path

import pytest

from nict.guest import GuestImage, GuestVm

# QEMU's own network device shows that the stock driver works before the project
# has a device. It has no backend and sends nothing.
QEMU_NETWORK_CARD = ("-device", "virtio-net-pci")


@pytest.fixture(scope="module")
def image(tmp_path_factory):
    return GuestImage.build(tmp_path_factory.mktemp("image"))


@pytest.fixture(scope="module")
def guest(image, tmp_path_factory):
    directory = tmp_path_factory.mktemp("guest")
    with GuestVm(image, directory, arguments=QEMU_NETWORK_CARD) as vm:
        yield vm


def test_cap_13_unmodified_kernel_binds_virtio_net(guest):
    assert guest.run("uname -r").output == b"6.8.0-163-generic\n"
    driver = guest.run("readlink /sys/bus/virtio/devices/virtio0/driver")
    assert driver.code == 0
    assert driver.output.endswith(b"/drivers/virtio_net\n")
    # The kernel reports 0 for itself if nothing foreign was ever loaded.
    assert guest.run("cat /proc/sys/kernel/tainted").output == b"0\n"


def test_cap_13_tools_run(guest):
    # BusyBox has a small ip of its own, which must not stand in for the real one.
    assert guest.run("ip -V").output.startswith(b"ip utility, iproute2-6.19")
    assert guest.run("ethtool --version").output == b"ethtool version 6.19\n"
    done = guest.run("ip link set lo up && ping -c 1 -W 1 127.0.0.1")
    assert done.code == 0, done.output


@pytest.mark.parametrize("code", [0, 1, 7, 255])
def test_cap_13_exit_code_and_both_streams(guest, code):
    done = guest.run(f"echo out; echo err >&2; exit {code}")
    assert (done.code, done.output) == (code, b"out\nerr\n")


def test_cap_13_output_is_kept_byte_for_byte(guest):
    # Every byte value, no newline at the end, and more than any buffer on the way.
    script = 'i=0; while [ $i -lt 256 ]; do printf "\\\\$(printf %03o $i)"; i=$((i+1)); done'
    assert guest.run(script).output == bytes(range(256))
    assert guest.run("true").output == b""
    large = guest.run("yes 0123456789abcde | head -c 300000")
    assert large.output == (b"0123456789abcde\n" * 18750)


def test_cap_13_output_cannot_imitate_the_agent(guest):
    # The same text as a reply, a heartbeat and a new agent would send.
    fake = "nict-agent ready\\nalive\\n1 0 0\\n2 0 5\\nhello99 0 0\\n"
    done = guest.run(f"printf '{fake}'; exit 3")
    assert (done.code, done.output) == (3, fake.encode().replace(b"\\n", b"\n"))
    assert guest.run("echo still in step").output == b"still in step\n"


def test_cap_13_kernel_messages_stay_out_of_the_output(guest):
    done = guest.run("echo before; echo '<1>planted kernel message' > /dev/kmsg; echo after")
    assert done.output == b"before\nafter\n"
    assert "planted kernel message" in guest.console()


def test_cap_13_command_longer_than_the_heartbeat_interval(guest):
    done = guest.run("sleep 3; echo done")
    assert (done.code, done.output) == (0, b"done\n")


def test_cap_13_two_builds_are_identical(image, tmp_path):
    again = GuestImage.build(tmp_path)

    def digest(path: Path) -> str:
        return hashlib.sha256(path.read_bytes()).hexdigest()

    assert digest(again.kernel) == digest(image.kernel)
    assert digest(again.initramfs) == digest(image.initramfs)


def test_cap_13_kernel_is_the_one_of_the_package(image, tmp_path):
    package = Path("/opt/guest/linux-image.deb")
    subprocess.run(["dpkg-deb", "--extract", package, tmp_path], check=True)
    packaged = next((tmp_path / "boot").glob("vmlinuz-*"))
    assert packaged.read_bytes() == image.kernel.read_bytes()
    shutil.rmtree(tmp_path / "boot")
