"""One device process and one Linux guest that uses it."""

from collections.abc import Sequence
from pathlib import Path
from types import TracebackType
from typing import Self

from nict.guest import GuestImage, GuestLostError, GuestVm
from nict.nic import SOCKET, NicProcess

# The device of docs/plan.md, stage 0.
VHOST_USER_DEVICE = (
    *("-chardev", f"socket,id=nic,path={SOCKET}"),
    "-device",
    "vhost-user-test-device-pci,chardev=nic,virtio-id=1,num_vqs=9,vq_size=256,config_size=24",
)


class GuestPanicError(AssertionError):
    """The kernel of the guest crashed. That is a failed check."""


class Testbed:
    """Starts the device, then the guest, and ends both. The state of a run follows
    docs/automation.md: a crash of the device or of the guest kernel is a FAIL. A
    guest that is gone for another reason is an ERROR, unless a check had failed."""

    __test__ = False  # not a pytest class

    def __init__(
        self, program: Path, image: GuestImage, directory: Path, options: Sequence[str] = ()
    ) -> None:
        """The options go to the device."""
        self._program = program
        self._options = options
        self._image = image
        self._directory = directory

    def __enter__(self) -> Self:
        self.nic = NicProcess(self._program, self._directory, self._options)
        try:
            self.nic.wait_until_ready()
            self.guest = self.boot_guest()
        except BaseException:
            self.nic.stop()
            raise
        return self

    def boot_guest(self) -> GuestVm:
        guest = GuestVm(self._image, self._directory, arguments=VHOST_USER_DEVICE)
        return guest.__enter__()

    def __exit__(
        self,
        kind: type[BaseException] | None,
        error: BaseException | None,
        trace: TracebackType | None,
    ) -> None:
        lost = error if isinstance(error, GuestLostError) else None
        try:
            if error is None:
                lost = self._missing_sign_of_life()
            # First of all, because a dead device also explains a lost guest.
            self.nic.check_alive()
            if lost and "Kernel panic" in self.guest.console():
                raise GuestPanicError("the guest kernel panicked")
            if lost and error is None:
                raise lost
        finally:
            try:
                self.guest.stop()
            finally:
                self.nic.stop()

    def _missing_sign_of_life(self) -> GuestLostError | None:
        """A passed test must not hide that its guest died at the end. A process
        that was just killed still looks alive, so only an answer counts."""
        try:
            self.guest.run("true")
        except GuestLostError as lost:
            return lost
        return None
