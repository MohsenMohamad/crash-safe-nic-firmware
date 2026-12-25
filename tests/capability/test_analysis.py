"""CAP-05, CAP-06, CAP-14, CAP-18, CAP-19, CAP-22 and CAP-23."""

import os
import re
import subprocess
from pathlib import Path

import pytest

LENGTH_CHECK = """\
#include <stdint.h>
uint32_t nondet_u32(void);
[[nodiscard]] static bool length_ok(uint32_t length, uint32_t nu, uint32_t nm) {
    return length == EXPRESSION;
}
int main(void) {
    uint32_t length = nondet_u32(), nu = nondet_u32(), nm = nondet_u32();
    uint64_t exact = 8 + 6 * ((uint64_t)nu + (uint64_t)nm);
    __CPROVER_assert(length_ok(length, nu, nm) == (length == exact), "exact length");
    unsigned steps = 0;
    for (unsigned i = 0; i < ROUNDS; ++i) { steps++; }
    __CPROVER_assert(steps == ROUNDS, "all rounds");
}
"""


def test_cap_05_cbmc(tool, tmp_path):
    (tmp_path / "length.c").write_text(LENGTH_CHECK)
    base = ["cbmc", "--c23", "length.c", "--unwind", "5", "--unwinding-assertions"]
    exact = "-DEXPRESSION=8 + 6 * ((uint64_t)nu + (uint64_t)nm)"

    def failures(*defines: str) -> tuple[int, list[str]]:
        done = tool(*base, *defines)
        assert "[main.assertion.1]" in done.stdout, done.stdout
        return done.returncode, re.findall(r"^\[(\S+)\].*: FAILURE$", done.stdout, re.MULTILINE)

    assert failures(exact, "-DROUNDS=4") == (0, [])
    wraps = "-DEXPRESSION=8U + 6U * (nu + nm)"
    assert failures(wraps, "-DROUNDS=4") == (10, ["main.assertion.1"])
    code, failed = failures(exact, "-DROUNDS=6")
    assert code == 10
    assert "main.unwind.0" in failed
    assert "main.assertion.1" not in failed


CLEAN = """\
#include <stddef.h>
#include <stdlib.h>
static int values[4] = {1, 2, 3, 4};
[[nodiscard]] int read_last(void);
[[nodiscard]] int read_first(size_t count);
[[nodiscard]] const int *address(void);
int read_last(void) { return values[3]; }
int read_first(size_t count) {
    int *numbers = calloc(count, sizeof(int));
    if (numbers == NULL) { return 0; }
    int first = *numbers;
    free(numbers);
    return first;
}
const int *address(void) {
    static int local = 1;
    return &local;
}
"""
FAULTS = {
    "out-of-bounds": ("values[3]", "values[4]"),
    "null": ("if (numbers == NULL) { return 0; }", "if (numbers != NULL) { return 0; }"),
    "stack-address": ("static int local", "int local"),
}
ANALYZERS = {
    "cppcheck": (
        ["cppcheck", "--std=c23", "--enable=warning", "--error-exitcode=1", "--quiet", "sample.c"],
        {
            "out-of-bounds": r"\[arrayIndexOutOfBounds\]",
            "null": r"\[nullPointer",
            "stack-address": r"\[returnDanglingLifetime\]",
        },
    ),
    "gcc": (
        ["gcc-15", "-std=c23", "-O1", "-fanalyzer", "-Werror", "-c", "sample.c"],
        {
            "out-of-bounds": r"\[-Werror=(analyzer-out-of-bounds|array-bounds)",
            "null": r"\[-Werror=analyzer-null-dereference\]",
            "stack-address": r"\[-Werror=return-local-addr\]",
        },
    ),
    "clang-tidy": (
        [
            "clang-tidy-21",
            "--config={}",
            "--checks=-*,clang-analyzer-*",
            "--warnings-as-errors=*",
            "sample.c",
            "--",
            "-std=c23",
        ],
        {
            "out-of-bounds": r"\[clang-analyzer-security.ArrayBound",
            "null": r"\[clang-analyzer-core.NullDereference",
            "stack-address": r"\[clang-analyzer-core.StackAddressEscape",
        },
    ),
}


@pytest.mark.parametrize("analyzer", ANALYZERS)
def test_cap_06_static_analysis(tool, tmp_path, analyzer):
    command, reasons = ANALYZERS[analyzer]
    source = tmp_path / "sample.c"
    source.write_text(CLEAN)
    clean = tool(*command)
    assert clean.returncode == 0, clean.stdout
    for fault, (good, bad) in FAULTS.items():
        assert CLEAN.count(good) == 1
        source.write_text(CLEAN.replace(good, bad))
        planted = tool(*command)
        assert planted.returncode != 0, fault
        assert re.search(reasons[fault], planted.stdout), planted.stdout


def test_cap_22_ctcache(tool, tmp_path):
    """The real clang-tidy leaves a line in a file each time it checks."""
    counter = tmp_path / "clang-tidy"
    counter.write_text(
        '#!/bin/sh\ncase "$*" in *--dump-config*) ;; *) echo >> checked ;; esac\n'
        'exec clang-tidy-21 "$@"\n'
    )
    counter.chmod(0o755)
    settings = {"KEEP_COMMENTS": "1", "HASH_INCLUDED_FILES": "1", "DIR": str(tmp_path / "cache")}
    env = os.environ | {f"CTCACHE_{name}": value for name, value in settings.items()}
    check = "--config={Checks: '-*,bugprone-macro-parentheses', WarningsAsErrors: '*', "
    check += "HeaderFilterRegex: '.*'}"
    command = ["clang-tidy-cache", counter, check, "sample.c", "--", "clang-21", "-c", "sample.c"]
    command += ["-o", "sample.o"]
    macro = "#define TWICE(x) x * 2"
    for faulty in ("sample.c", "sample.h"):
        (tmp_path / "sample.h").write_text("#pragma once\n")
        (tmp_path / "sample.c").write_text('#include "sample.h"\n')
        with (tmp_path / faulty).open("a") as file:
            file.write(f"{macro} // NOLINT\n")
        (tmp_path / "checked").write_text("")
        for _ in range(2):
            clean = tool(*command, env=env)
            assert clean.returncode == 0, clean.stdout
        assert (tmp_path / "checked").read_text() == "\n"
        text = (tmp_path / faulty).read_text()
        (tmp_path / faulty).write_text(text.replace(" // NOLINT", ""))
        planted = tool(*command, env=env)
        assert planted.returncode != 0
        assert "[bugprone-macro-parentheses" in planted.stdout


def test_cap_23_ccache(tool, tmp_path):
    env = os.environ | {"CCACHE_DIR": str(tmp_path / "cache")}

    def build(expected_code=0):
        """Compiles the sample, and returns how often ccache had the object."""
        tool("ccache", "--zero-stats", env=env)
        command = ["ccache", "gcc-15", "-Wall", "-Werror", "-c", "sample.c", "-o", "sample.o"]
        done = tool(*command, env=env)
        assert done.returncode == expected_code, done.stdout
        statistics = tool("ccache", "--print-stats", env=env).stdout
        return sum(
            map(int, re.findall(r"^(?:direct|preprocessed)_cache_hit\s+(\d+)$", statistics, re.M))
        )

    header, source = tmp_path / "sample.h", tmp_path / "sample.c"
    header.write_text("enum { VALUE = 1 };\n")
    source.write_text('#include "sample.h"\nint value(void) { return VALUE; }\n')
    assert build() == 0
    first = (tmp_path / "sample.o").read_bytes()
    (tmp_path / "sample.o").unlink()
    assert build() == 1
    assert (tmp_path / "sample.o").read_bytes() == first
    header.write_text("enum { VALUE = 2 };\n")
    assert build() == 0
    assert (tmp_path / "sample.o").read_bytes() != first
    source.write_text("int value(void) { int unused; return 1; }\n")
    for _ in range(2):
        assert build(expected_code=1) == 0


# Tool, file name, command, clean text, planted text, expected reason.
LINTERS = {
    "mypy": (
        "sample.py",
        ["mypy", "--strict", "--cache-dir=/dev/null", "sample.py"],
        "def double(value: int) -> int:\n    return 2 * value\n",
        "def double(value: int) -> str:\n    return 2 * value\n",
        r"\[return-value\]",
    ),
    "ruff": (
        "sample.py",
        ["ruff", "check", "--no-cache", "--isolated", "sample.py"],
        "import os\n\nprint(os.name)\n",
        "import os\n",
        "F401",
    ),
    "shellcheck": (
        "sample.sh",
        ["shellcheck", "sample.sh"],
        '#!/bin/sh\nrm "$1"\n',
        "#!/bin/sh\nrm $1\n",
        "SC2086",
    ),
    "clang-format": (
        "sample.cpp",
        ["clang-format-21", "--style=Google", "--dry-run", "--Werror", "sample.cpp"],
        "int main() { return 0; }\n",
        "int main() {return 0;}\n",
        "clang-format-violations",
    ),
    "hypothesis": (
        "sample.py",
        ["python3", "sample.py"],
        "from hypothesis import given, strategies as st\n"
        "@given(st.integers())\ndef test(x):\n    assert x < 1000 or x >= 1000\ntest()\n",
        "from hypothesis import given, strategies as st\n"
        "@given(st.integers())\ndef test(x):\n    assert x < 1000\ntest()\n",
        # The smallest input that fails. This shows that shrinking works.
        r"x=1000\b",
    ),
}


@pytest.mark.parametrize("linter", LINTERS)
def test_cap_14_linters(tool, tmp_path, linter):
    name, command, clean, planted, reason = LINTERS[linter]
    (tmp_path / name).write_text(clean)
    accepted = tool(*command)
    assert accepted.returncode == 0, accepted.stdout
    (tmp_path / name).write_text(planted)
    refused = tool(*command)
    assert refused.returncode == 1, refused.stdout
    assert re.search(reason, refused.stdout), refused.stdout


WORKFLOW = """\
name: sample
on: pull_request
permissions: {}
concurrency:
  group: ${{ github.workflow }}-${{ github.ref }}
  cancel-in-progress: true
jobs:
  sample:
    name: sample
    runs-on: ubuntu-26.04
    steps:
      - run: echo "$TITLE"
        env:
          TITLE: ${{ github.event.pull_request.title }}
"""


def test_cap_18_zizmor(tool, tmp_path):
    workflow = tmp_path / ".github/workflows/sample.yml"
    workflow.parent.mkdir(parents=True)
    scan = ["zizmor", "--offline", "--no-progress", "--no-config", ".github"]
    workflow.write_text(WORKFLOW)
    clean = tool(*scan)
    assert clean.returncode == 0, clean.stdout
    workflow.write_text(WORKFLOW.replace('"$TITLE"', '"${{ github.event.pull_request.title }}"'))
    planted = tool(*scan)
    assert planted.returncode != 0
    assert "error[template-injection]" in planted.stdout


def test_cap_19_actions_lockfile(tool, tmp_path):
    """Uses the workflows of this repository, so the clean half is a real lockfile."""
    copied = tmp_path / ".github/workflows"
    copied.mkdir(parents=True)
    for source in Path(".github/workflows").iterdir():
        (copied / source.name).write_bytes(source.read_bytes())
    subprocess.run(["git", "init", "--quiet", tmp_path], check=True)

    clean = tool("gh-actions-lock", "--verify-local")
    assert clean.returncode == 0, clean.stdout
    workflow = copied / "ci.yml"
    text = workflow.read_text()
    changed = re.sub(r"actions/checkout@v[\d.]+", "actions/checkout@v1.0.0", text)
    assert changed != text
    workflow.write_text(changed)
    planted = tool("gh-actions-lock", "--verify-local")
    assert planted.returncode == 1
    assert "actions/checkout@v1.0.0" in planted.stdout
