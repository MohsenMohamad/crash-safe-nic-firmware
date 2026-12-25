"""CAP-13, planted fault. In a file of its own, so that its wait of 30 s runs beside
the other tests."""

import subprocess
import time

import pytest

from nict.guest import GuestImage, GuestLostError, GuestVm


def test_cap_13_image_without_agent_is_an_error_at_the_boot_deadline(tmp_path):
    image = GuestImage.build(tmp_path)
    root = tmp_path / "root"
    root.mkdir()
    unpack = f"gzip -dc {image.initramfs} | cpio --quiet -id --no-absolute-filenames"
    subprocess.run(["sh", "-c", unpack], cwd=root, check=True)
    (root / "agent").unlink()
    planted = tmp_path / "planted.img"
    pack = f"find . | cpio --quiet -o -H newc -R 0:0 | gzip > {planted}"
    subprocess.run(["sh", "-c", pack], cwd=root, check=True)

    vm = GuestVm(GuestImage(kernel=image.kernel, initramfs=planted), tmp_path, boot_deadline=30)
    started = time.monotonic()
    with pytest.raises(GuestLostError, match="boot deadline"), vm:
        pass
    assert 30 <= time.monotonic() - started < 40
    # The guest itself was alive, so only the agent was missing.
    assert "nict: user space is up" in vm.console()
    assert not vm.is_running()
