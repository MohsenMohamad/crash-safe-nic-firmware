"""The guest-smoke job builds the device and the guest image before these tests."""

from pathlib import Path

import pytest

from nict.guest import GuestImage
from nict.testbed import Testbed


def pytest_addoption(parser):
    parser.addoption(
        "--device",
        type=Path,
        default=Path("build/gcc/adapter/fixed_device"),
        help="the device process, for example one with a planted defect",
    )


@pytest.fixture
def testbed(request, tmp_path):
    """Not started yet, so that a test sees every error of its `with` block."""
    built = Path("build/guest")
    image = GuestImage(kernel=built / "vmlinuz", initramfs=built / "guest.img")
    return Testbed(request.config.getoption("--device"), image, tmp_path)
