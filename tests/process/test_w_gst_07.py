"""W-GST-07: an unmodified Linux guest uses the card with its firmware. The expected
results are in docs/verification/stage-3.md, Linux."""

from nict.nic import smoke_problems


def test_boot_and_pings(smoke_test, device):
    nic, _ = smoke_test(device)
    assert smoke_problems(nic, 100) == []


def test_neighbor_without_firmware(smoke_test, request):
    _, requests = smoke_test(request.config.getoption("--fixed-device"))
    assert [each["sequence"] for each in requests] == list(range(100))
