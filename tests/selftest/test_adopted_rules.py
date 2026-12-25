"""Each adopted rule of docs/standards.md names a check that catches a sample of the
fault, and code in the style of the project passes all of them."""

import re
import subprocess

import pytest

from nict import jobs, structure, tables

SAMPLES = jobs.ROOT / "tests/selftest/rules"
STANDARDS = (jobs.ROOT / "docs/standards.md").read_text(encoding="utf-8")
TOOLCHAIN = (jobs.ROOT / "docs/toolchain.md").read_text(encoding="utf-8")
FLAGS = [*structure.firmware_flags(TOOLCHAIN), f"-I{jobs.ROOT}"]
CHECKS = {
    check: tool
    for tool in ("GCC", "clang-tidy", "cppcheck")
    for check in structure.adopted_checks(STANDARDS, tool)
}
FAULTS = dict(
    re.findall(r"^// (\S+)\n(.*?)(?=^// \S+\n|\Z)", (SAMPLES / "faults.c").read_text(), re.M | re.S)
)


def output(*command):
    done = subprocess.run(command, capture_output=True, text=True, check=False)
    return done.stdout + done.stderr


def findings(tool, path, *leave_out):
    """The names of the checks that report something."""
    if tool == "GCC":
        text = output(
            "gcc-15", *FLAGS, "-Wno-error", "-O1", "-fanalyzer", "-c", path, "-o", "/dev/null"
        )
        return {name.removesuffix("=") for name in re.findall(r"\[(-W[\w-]+=?)\S*\]$", text, re.M)}
    if tool == "clang-tidy":
        checks = ",".join(f"-{check}" for check in leave_out)
        config = f"--config-file={jobs.ROOT / '.clang-tidy'}"
        text = output("clang-tidy-21", "--quiet", config, f"--checks={checks}", path, "--", *FLAGS)
        return {n for names in re.findall(r"\[([\w.,-]+)\]$", text, re.M) for n in names.split(",")}
    text = output(*structure.CPPCHECK_RULES, f"-I{jobs.ROOT}", path)
    return {line.rpartition(" ")[2] for line in text.splitlines()}


def test_each_check_has_one_sample():
    assert sorted(FAULTS) == sorted(CHECKS)
    listed = list(tables.markdown_rows(STANDARDS, ("Rule", "MISRA C", "CERT C", "Checked by")))
    by_tool = [row for row in listed if row[3].split()[0] in ("GCC", "clang-tidy", "cppcheck")]
    assert len(by_tool) == len(CHECKS)
    others = {row[3] for row in listed if row not in by_tool}
    assert others == {"static `W-FWK-03`", "Review"}


@pytest.mark.parametrize("check", CHECKS)
def test_the_named_tool_catches_the_fault(tmp_path, check):
    sample = tmp_path / "sample.c"
    sample.write_text(f"#include <stdint.h>\n{FAULTS[check]}")
    assert check in findings(CHECKS[check], sample)


def test_the_rules_accept_the_style_of_the_project():
    clean = SAMPLES / "clean.c"
    assert findings("GCC", clean) == set()
    left_out = [
        "modernize-use-nullptr",
        "clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling",
    ]
    assert all(f"`{check}`" in STANDARDS for check in left_out)
    assert findings("clang-tidy", clean, *left_out) == set()
    assert findings("cppcheck", clean) & set(CHECKS) == set()
