"""Shared helpers. Each capability test shows both halves: the tool accepts a
clean case, and it catches a planted fault for the intended reason."""

import subprocess
from collections.abc import Callable
from pathlib import Path

import pytest

Tool = Callable[..., subprocess.CompletedProcess[str]]


@pytest.fixture
def tool(tmp_path: Path) -> Tool:
    """Runs a command in the temporary directory. Standard error joins the output."""

    def run(*command: str | Path, env: dict[str, str] | None = None) -> object:
        return subprocess.run(
            [str(part) for part in command],
            cwd=tmp_path,
            env=env,
            stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            timeout=120,
            check=False,
        )

    return run  # type: ignore[return-value]
