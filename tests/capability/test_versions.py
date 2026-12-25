"""Every tool of tools/versions.toml is in the image, with exactly that version."""

import re
import shlex
import tomllib
from pathlib import Path

import pytest

TOOLS = tomllib.loads(Path("tools/versions.toml").read_text(encoding="utf-8"))["tools"]


def names_version(output: str, version: str) -> bool:
    return re.search(rf"(?<![\d.]){re.escape(version)}(?!\.?\d)", output) is not None


@pytest.mark.parametrize("name", TOOLS)
def test_installed_version(tool, name):
    found = tool(*shlex.split(TOOLS[name]["probe"]))
    assert found.returncode == 0, found.stdout
    assert names_version(found.stdout, TOOLS[name]["version"]), found.stdout


@pytest.mark.parametrize("other", ["115.2.0", "15.2.01", "15.2.0.1", "15.2"])
def test_a_similar_version_is_not_accepted(other):
    assert names_version("gcc 15.2.0-16ubuntu1", "15.2.0")
    assert not names_version(f"gcc {other}-16ubuntu1", "15.2.0")
