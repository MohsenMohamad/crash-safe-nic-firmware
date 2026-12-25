"""The Linux guest in QEMU."""

import socket
import subprocess
from collections.abc import Sequence
from dataclasses import dataclass
from pathlib import Path
from types import TracebackType
from typing import Self

from nict import deadlines
from nict.agent import AgentConnection, CommandResult, GuestLostError
from nict.processes import ProcessGroup

__all__ = ["CommandResult", "GuestImage", "GuestLostError", "GuestVm"]


@dataclass(frozen=True, slots=True, kw_only=True)
class GuestImage:
    kernel: Path
    initramfs: Path

    @classmethod
    def build(cls, directory: Path) -> Self:
        subprocess.run(["tools/guest/build.sh", directory], check=True)
        return cls(kernel=directory / "vmlinuz", initramfs=directory / "guest.img")


class GuestVm:
    """One guest. It boots when the `with` block starts and is gone when it ends.
    The files console.log, qemu.log and agent.log stay in the directory."""

    def __init__(
        self,
        image: GuestImage,
        directory: Path,
        *,
        arguments: Sequence[str] = (),
        boot_deadline: float = deadlines.GUEST_BOOT,
    ) -> None:
        self._image = image
        self._directory = directory.absolute()
        self._arguments = arguments
        self._boot_deadline = boot_deadline
        self._qemu: ProcessGroup | None = None

    def __enter__(self) -> Self:
        self._host_end, guest_end = socket.socketpair()
        with guest_end:
            command = self._command(agent_fd=guest_end.fileno())
            self._qemu = ProcessGroup(
                command, self._directory, "qemu.log", pass_fds=[guest_end.fileno()]
            )
        self._agent = AgentConnection(self._host_end)
        try:
            self._agent.wait_until_ready(self._boot_deadline)
        except BaseException:
            self.stop()
            raise
        return self

    def __exit__(
        self,
        kind: type[BaseException] | None,
        error: BaseException | None,
        trace: TracebackType | None,
    ) -> None:
        self.stop()

    def _command(self, *, agent_fd: int) -> list[str | Path]:
        """The command line of docs/plan.md. The first serial line is the console,
        the second one belongs to the agent."""
        return [
            "qemu-system-x86_64",
            *("-M", "q35,memory-backend=m", "-m", "512"),
            *("-accel", "tcg", "-cpu", "max", "-smp", "2"),
            *("-object", "memory-backend-memfd,id=m,size=512M,share=on"),
            *("-kernel", self._image.kernel.absolute()),
            *("-initrd", self._image.initramfs.absolute()),
            *("-append", "console=ttyS0 panic=-1"),
            *("-display", "none", "-monitor", "none", "-no-reboot", "-nic", "none"),
            *("-serial", "file:console.log"),
            *("-chardev", f"socket,id=agent,fd={agent_fd}", "-serial", "chardev:agent"),
            *self._arguments,
        ]

    @property
    def qemu(self) -> ProcessGroup:
        if self._qemu is None:
            raise RuntimeError("the guest was never started")
        return self._qemu

    def is_running(self) -> bool:
        return self._qemu is not None and self._qemu.is_running()

    def run(self, command: str, *, deadline: float = deadlines.STEP) -> CommandResult:
        with (self._directory / "agent.log").open("ab") as log:
            log.write(f"$ {command}\n".encode())
            log.flush()
            result = self._agent.run(command, deadline=deadline)
            log.write(result.output + f"[{result.code}]\n".encode())
        return result

    def console(self) -> str:
        """What the kernel and the init scripts printed so far."""
        return (self._directory / "console.log").read_text(encoding="utf-8", errors="replace")

    def stop(self) -> None:
        self._host_end.close()
        self.qemu.stop()
