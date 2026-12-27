"""W-GST-07: an unmodified Linux guest uses the card with its firmware. The expected
results are in docs/verification/stage-3.md, Linux."""

import re

from nict.nic import smoke_problems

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


def test_boot_and_pings(boot, device):
    testbed = boot(device)
    with testbed:
        check_guest(testbed.guest)
        # The device records a request when it has left the card.
        testbed.nic.wait_for("echo_request", lambda all_: len(all_) >= PINGS)
    assert smoke_problems(testbed.nic, PINGS) == []


def test_neighbor_without_firmware(boot, request):
    testbed = boot(request.config.getoption("--fixed-device"))
    with testbed:
        check_guest(testbed.guest)
        requests = testbed.nic.wait_for("echo_request", lambda all_: len(all_) >= PINGS)
    assert [each["sequence"] for each in requests] == list(range(PINGS))
