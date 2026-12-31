"""The commands of docs/debugging.md work, and print what the page shows. Its numbers may be
older than the firmware, so any number stands for any other one."""

import re
import shutil
import subprocess

import pytest

from nict.jobs import ROOT

PAGE = ROOT / "docs/debugging.md"
COPY = ROOT / "build/example"
BLOCK = re.compile(r"^```(sh|text)\n(.*?)^```$", re.MULTILINE | re.DOTALL)
# The files of a run that failed. Which seeds fail changes with every new operation of the
# random host, and the page says so.
FILES = re.compile(r"build/random-host/primary-\d+\b")
WILD = re.compile(r"\.\.\.|0x[0-9a-f]+|\d+(?:\.\d+)?")
CAPTURE = "--capture "
PCAP_HEADER_BYTES = 24


def pattern(line):
    """The texts between numbers and points are literal."""
    parts, start = [], 0
    for wild in WILD.finditer(line):
        parts += [
            re.escape(line[start : wild.start()]),
            ".*" if wild[0] == "..." else r"(?:0x[0-9a-f]+|\d+(?:\.\d+)?)",
        ]
        start = wild.end()
    return "".join([*parts, re.escape(line[start:])])


def missing(shown, output):
    """The first line of the page that the output does not have, in this order."""
    lines = iter(output.splitlines())
    for line in shown.splitlines():
        wanted = re.compile(pattern(line))
        if not any(wanted.fullmatch(real) for real in lines):
            return line
    return None


@pytest.mark.parametrize(
    ("shown", "output", "expected"),
    [
        ("a 12\nb 0x1f\n", "a 7\nother\nb 3\n", None),
        ("a 12\nb\n", "b\na 12\n", "b"),
        ("a 12\n", "a x\n", "a 12"),
        ("FAIL seed 3 ...\n", "FAIL seed 4 and more\n", None),
        ("status = ERR (1)\n", "status = OK (0)\n", "status = ERR (1)"),
        ("result: PASS\n", "result: PASS, almost\n", "result: PASS"),
    ],
)
def test_lines_of_the_page(shown, output, expected):
    assert missing(shown, output) == expected


def run(commands, directory):
    return subprocess.run(
        ["bash", "-euc", commands],
        cwd=directory,
        stdin=subprocess.DEVNULL,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        check=False,
    )


def with_files_of(commands, output):
    """The commands with the files of a run that has failed: those of the page if it has."""
    failed = re.findall(rf"^  files: ({FILES.pattern})$", output, re.MULTILINE)
    named = set(FILES.findall(commands))
    return commands if not named or named <= set(failed) else FILES.sub(failed[0], commands)


REPORT = "  files: build/random-host/primary-17\n  files: build/random-host/primary-53\n"


@pytest.mark.parametrize(
    ("commands", "expected"),
    [
        ("replay build/random-host/primary-53/a", "replay build/random-host/primary-53/a"),
        ("replay build/random-host/primary-31/a", "replay build/random-host/primary-17/a"),
        ("replay build/run/a", "replay build/run/a"),
    ],
)
def test_files_of_a_run_that_failed(commands, expected):
    assert with_files_of(commands, REPORT) == expected


@pytest.mark.timeout(600)
def test_the_commands_of_the_page():
    blocks = BLOCK.findall(PAGE.read_text(encoding="utf-8"))
    first = [kind for kind, _ in blocks].index("sh")
    outputs: list[str] = []
    shutil.rmtree(COPY, ignore_errors=True)
    for index, (kind, text) in enumerate(blocks):
        if kind == "text":
            continue
        done = run(with_files_of(text, "".join(outputs)), COPY if outputs else ROOT)
        outputs.append(done.stdout)
        following, shown = blocks[index + 1]
        if following == "text":
            assert missing(shown, done.stdout) is None, done.stdout
        elif CAPTURE in text:
            # The replay shows the failure once more. It has no packet, so the file has none.
            assert done.returncode == 1, done.stdout
            capture = COPY / text.split(CAPTURE)[1].strip()
            assert capture.stat().st_size == PCAP_HEADER_BYTES
        else:
            assert done.returncode == 0, done.stdout
    # What the page shows of the job, before its first command.
    for _, text in blocks[:first]:
        assert missing(text, "".join(outputs)) is None
    assert len(outputs) >= 6
    # A failure leaves it as evidence.
    shutil.rmtree(COPY)
