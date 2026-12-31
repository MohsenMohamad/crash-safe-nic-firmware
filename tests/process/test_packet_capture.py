"""W-GST-07 with a packet capture. The expected results are in docs/verification/stage-3.md,
Packet capture with Linux."""

from nict import capture
from nict.nic import smoke_problems

FILE = "wire.pcap"
PINGS = 100
PAYLOAD = 1400


def test_every_frame_is_in_the_file(smoke_test, device, tmp_path):
    nic, requests = smoke_test(device, "--capture", FILE)
    assert smoke_problems(nic, PINGS) == []
    assert capture.problems(tmp_path / FILE, requests, PAYLOAD) == []


def test_neighbor_without_the_option(smoke_test, device, tmp_path):
    nic, _ = smoke_test(device)
    assert smoke_problems(nic, PINGS) == []
    assert not list(tmp_path.glob("*.pcap"))
