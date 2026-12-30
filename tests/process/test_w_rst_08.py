"""W-RST-08 with an unmodified Linux guest: the driver goes away and comes back. The expected
results are in docs/verification/stage-3.md, Linux."""

import re

from nict.nic import reload_problems

ADDRESS = "02:11:22:33:44:55"
FACTORY_MAC = "02:4e:49:43:00:01"
DRIVER = "/sys/bus/virtio/drivers/virtio_net"
PINGS_BEFORE = 10
PINGS_AFTER = 100


def run(guest, command, *, deadline=10):
    done = guest.run(command, deadline=deadline)
    assert done.code == 0, f"{command}: exit {done.code}, {done.output!r}"
    return done.output.decode().strip()


def check_pings(testbed, count, *, sent):
    """The answers in the guest. The device has recorded the pings before this one."""
    run(testbed.guest, "ip address add 10.0.0.1/24 dev eth0 && ip link set eth0 up")
    ping = run(testbed.guest, f"ping -c {count} -i 0.02 -s 1400 10.0.0.2", deadline=30)
    lines = re.findall(r"^1408 bytes from 10\.0\.0\.2: seq=(\d+) ", ping, re.M)
    assert [int(sequence) for sequence in lines] == list(range(count)), "answers in the guest"
    testbed.nic.wait_for("echo_request", lambda all_: len(all_) >= sent + count)


def reload_driver(testbed, *, address):
    """The new driver shows this address."""
    guest = testbed.guest
    run(guest, f"ip link set eth0 address {ADDRESS}")
    check_pings(testbed, PINGS_BEFORE, sent=0)
    run(guest, f"echo virtio0 > {DRIVER}/unbind")
    assert guest.run("test -e /sys/class/net/eth0").code == 1
    run(guest, f"echo virtio0 > {DRIVER}/bind")
    assert run(guest, "cat /sys/class/net/eth0/address") == address
    check_pings(testbed, PINGS_AFTER, sent=PINGS_BEFORE)
    assert run(guest, "cat /proc/sys/kernel/tainted") == "0"


def test_driver_reload(boot, device):
    testbed = boot(device)
    with testbed:
        reload_driver(testbed, address=ADDRESS)
    assert reload_problems(testbed.nic, PINGS_BEFORE, PINGS_AFTER, ADDRESS) == []


def test_neighbor_without_firmware(boot, request):
    """`fixed_device` keeps no address, so the guest sees the first one again."""
    testbed = boot(request.config.getoption("--fixed-device"))
    with testbed:
        reload_driver(testbed, address=FACTORY_MAC)
