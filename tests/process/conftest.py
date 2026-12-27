"""`ci/run.sh directed` builds the device process and the guest image before these tests."""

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

    def with_device(program):
        built = Path("build/guest")
        image = GuestImage(kernel=built / "vmlinuz", initramfs=built / "guest.img")
        return Testbed(program, image, tmp_path)

    return with_device
