"""The gate of stage 0 (docs/plan.md): an unmodified Linux guest uses the device.

Each test boots its own guest. What the guest reports and what the device recorded
are compared with the specification separately, never with each other only.
"""

import re
import signal

import pytest

# HIF-01, docs/spec/host-interface.md.
OFFERED_FEATURES = {5, 16, 17, 18, 19, 22, 23, 32, 53, 60}
FACTORY_MAC = "02:4e:49:43:00:01"
DEVICE = "/sys/bus/virtio/devices/virtio0"
DRIVER = "/sys/bus/virtio/drivers/virtio_net"


def run(guest, command, *, deadline=10):
    done = guest.run(command, deadline=deadline)
    assert done.code == 0, f"{command}: exit {done.code}, {done.output!r}"
    return done.output.decode().strip()


def bring_up(guest):
    run(guest, "ip address add 10.0.0.1/24 dev eth0 && ip link set eth0 up")


def check_ping(testbed, count, when=""):
    """The guest counts the replies and the device counts the requests."""
    name = f"ping{when}"
    before = len(testbed.nic.records("echo_request"))
    done = testbed.guest.run(f"ping -c {count} -i 0.02 10.0.0.2", deadline=30)
    lines = re.findall(r"^64 bytes from 10\.0\.0\.2: seq=(\d+) ", done.output.decode(), re.M)
    requests = testbed.nic.wait_for("echo_request", lambda all_: len(all_) >= before + count)
    requests = requests[before:]
    expected = list(range(count))
    assert [r["sequence"] for r in requests] == expected, f"{name}: requests at the device"
    assert len({r["identifier"] for r in requests}) == 1, f"{name}: one program sent them"
    assert [int(sequence) for sequence in lines] == expected, f"{name}: replies in the guest"
    assert done.code == 0, f"{name}: exit code"


def check_kernel_is_clean(testbed):
    """0 means no warning, no crash and no foreign module."""
    assert run(testbed.guest, "cat /proc/sys/kernel/tainted") == "0"


def test_the_stock_driver_binds(testbed):
    with testbed:
        guest = testbed.guest
        assert run(guest, "uname -r") == "6.8.0-163-generic"
        assert run(guest, f"readlink {DEVICE}/driver").endswith("/drivers/virtio_net")
        # The file has one digit for each bit, bit 0 first.
        digits = run(guest, f"cat {DEVICE}/features")
        assert {bit for bit, digit in enumerate(digits) if digit == "1"} == OFFERED_FEATURES
        accepted = testbed.nic.records("features")[-1]["value"]
        assert accepted == sum(1 << bit for bit in OFFERED_FEATURES)

        assert run(guest, "cat /sys/class/net/eth0/address") == FACTORY_MAC
        run(guest, "ip link set eth0 up")
        assert run(guest, "cat /sys/class/net/eth0/carrier") == "1"
        maximum, _, current = run(guest, "ethtool -l eth0").partition("Current hardware settings:")
        assert re.search(r"^Combined:\s+4$", maximum, re.M)
        assert re.search(r"^Combined:\s+[1-4]$", current, re.M)
        check_kernel_is_clean(testbed)


@pytest.mark.parametrize("count", [10, 100])
def test_pings(testbed, count):
    with testbed:
        bring_up(testbed.guest)
        check_ping(testbed, count)
        check_kernel_is_clean(testbed)


@pytest.mark.parametrize("address", ["02:11:22:33:44:55", "02:11:22:33:44:00"])
def test_a_new_mac_address_arrives_as_command_1_1(testbed, address):
    with testbed:
        assert [c for c in testbed.nic.records("control") if c["class"] == 1] == []
        run(testbed.guest, f"ip link set eth0 address {address}")
        commands = [c for c in testbed.nic.records("control") if c["class"] == 1]
        assert [(c["command"], c["length"]) for c in commands] == [(1, 6)], "MAC: command"
        assert commands[0]["data"] == address.replace(":", ""), "MAC: bytes at the device"
        assert run(testbed.guest, "cat /sys/class/net/eth0/address") == address


def test_traffic_after_a_driver_reload(testbed):
    with testbed:
        guest, nic = testbed.guest, testbed.nic
        bring_up(guest)
        check_ping(testbed, 10)
        run(guest, f"echo virtio0 > {DRIVER}/unbind")
        assert guest.run("test -e /sys/class/net/eth0").code == 1
        run(guest, f"echo virtio0 > {DRIVER}/bind")
        # VHU-05: the control queue starts again at 0.
        assert [r["value"] for r in nic.records("control_queue_base")] == [0, 0]
        assert len(nic.records("driver_ready")) == 2
        bring_up(guest)
        check_ping(testbed, 20, " after the reload")
        check_kernel_is_clean(testbed)


def test_a_new_guest_after_qemu_was_killed(testbed):
    """VHU-08, as far as it applies without firmware."""
    with testbed:
        bring_up(testbed.guest)
        check_ping(testbed, 10)
        testbed.guest.qemu.signal(signal.SIGKILL)
        testbed.guest.stop()
        testbed.nic.wait_for("disconnect", bool)
        testbed.guest = testbed.boot_guest()
        bring_up(testbed.guest)
        check_ping(testbed, 10)
        assert len(testbed.nic.records("connected")) == 2
