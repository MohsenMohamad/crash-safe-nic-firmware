"""AUT-45: the jobs `tidy-<n>` leave no file out, and each of them reports a finding.
AUT-47: they check a file again after every change that can matter to it."""

import os
import shutil
from pathlib import Path

import pytest

from nict import jobs, tables, tidy
from nict.results import InfrastructureError, State, exit_code

PARTS = ["tidy-1", "tidy-2", "tidy-3"]
# Enough names for each part to get one of both languages.
SOURCES = [f"source{number}.{kind}" for number in range(6) for kind in ("c", "cpp")]
CLEAN = "return value;"
# A body without braces.
FAULT = "if (value > 0) return 1; return 0;"
PROJECT = f"""\
cmake_minimum_required(VERSION 4.2)
project(sample LANGUAGES C CXX)
add_library(sample STATIC {" ".join(SOURCES)})
target_include_directories(sample PRIVATE .)
"""


def object_of(source):
    return f"CMakeFiles/sample.dir/{source}.o"


@pytest.fixture
def project(tmp_path, monkeypatch):
    for name in ("CMakePresets.json", ".clang-tidy"):
        shutil.copy(jobs.ROOT / name, tmp_path)
    (tmp_path / "CMakeLists.txt").write_text(PROJECT)
    (tmp_path / "ci").mkdir()
    (tmp_path / "ci/jobs.txt").write_text("\n".join(["clang", *PARTS]))
    names = [source.replace(".", "_") for source in SOURCES]
    # .clang-tidy names the folders whose headers it reports.
    (tmp_path / "interface").mkdir()
    declarations = "".join(f"int {name}(int value);\n" for name in names)
    (tmp_path / "interface/sample.h").write_text(f"#pragma once\n{declarations}")
    for name, source in zip(names, SOURCES, strict=True):
        code = f'#include "interface/sample.h"\nint {name}(int value) {{ {CLEAN} }}\n'
        (tmp_path / source).write_text(code)
    monkeypatch.setenv("NICT_CACHE", str(tmp_path / "cache/one"))
    monkeypatch.chdir(tmp_path)
    return tmp_path


@pytest.mark.parametrize("count", [1, 2, 3, 8])
def test_every_object_is_in_exactly_one_part(count):
    objects = [f"{number}.o" for number in range(200)]
    listed = ["lint", *(f"tidy-{number}" for number in range(1, count + 1)), "gcc"]
    shares = [tidy.share(objects, part, listed) for part in listed[1:-1]]
    assert sorted(name for own in shares for name in own) == sorted(objects)
    assert all(shares)


def test_a_new_part_moves_no_object_between_the_others():
    objects = [f"{number}.o" for number in range(200)]
    four = [*PARTS, "tidy-4"]
    for part in PARTS:
        assert set(tidy.share(objects, part, four)) < set(tidy.share(objects, part, PARTS))


def test_ci_has_a_part():
    assert any(tidy.PART.fullmatch(job) for job in tables.listed_jobs())


def test_a_part_that_is_not_listed_is_an_error():
    with pytest.raises(InfrastructureError, match="tidy-4 is not in"):
        tidy.share(["one.o"], "tidy-4", PARTS)


def test_clean_files_pass_and_each_is_checked_once(project):
    built = []
    for part in PARTS:
        assert exit_code(jobs.run_job(part, [])) == 0
        built += (project / "build/tidy").rglob("*.o")
        shutil.rmtree(project / "build")
    assert sorted(path.name for path in built) == sorted(f"{source}.o" for source in SOURCES)


@pytest.mark.parametrize("kind", ["c", "cpp"])
@pytest.mark.parametrize("part", PARTS)
def test_a_finding_fails_the_part_with_the_file(project, part, kind):
    own = [name for name in SOURCES if tidy.part_of(object_of(name), PARTS) == part]
    fault = project / next(name for name in own if name.endswith(f".{kind}"))
    fault.write_text(fault.read_text().replace(CLEAN, FAULT))
    assert {name: exit_code(jobs.run_job(name, [])) for name in PARTS} == {
        name: int(name == part) for name in PARTS
    }
    assert exit_code(jobs.run_job("tidy", [])) == 1


def test_a_part_without_files_is_an_error(project):
    (project / "CMakeLists.txt").write_text(
        PROJECT.replace(" ".join(SOURCES), SOURCES[0]),
    )
    results = {part: jobs.run_job(part, [])[-1] for part in PARTS}
    owner = tidy.part_of(object_of(SOURCES[0]), PARTS)
    assert results.pop(owner).state is State.PASS
    assert {result.state for result in results.values()} == {State.ERROR}
    assert all("no file to check" in result.reason for result in results.values())


# Notes which files the real clang-tidy checks.
SPY = """\
#!/bin/sh
case " $* " in
  *" --dump-config "*) ;;
  *) for word; do
       case "$word" in
         --) break ;;
         *.c|*.cpp) echo "$word" >> checked.txt ;;
       esac
     done ;;
esac
exec {real} "$@"
"""


@pytest.fixture
def checked(project, monkeypatch):
    """Runs a job and returns the files that clang-tidy checked, with the exit code."""
    (project / "bin").mkdir()
    spy = project / "bin/clang-tidy-21"
    spy.write_text(SPY.format(real=shutil.which("clang-tidy-21")))
    spy.chmod(0o755)
    monkeypatch.setenv("PATH", f"{spy.parent}:{os.environ['PATH']}")
    (project / "ci/jobs.txt").write_text("tidy-1\n")
    log = project / "build/tidy/checked.txt"

    def run(job="tidy-1"):
        log.unlink(missing_ok=True)
        code = exit_code(jobs.run_job(job, []))
        lines = log.read_text().split() if log.exists() else []
        assert len(lines) == len(set(lines))
        return {Path(line).name for line in lines}, code

    # Every file passes once, and is then left out.
    assert run() == (set(SOURCES), 0)
    assert run() == (set(), 0)
    return run


def edit(name, old, new):
    text = Path(name).read_text()
    assert old in text
    Path(name).write_text(text.replace(old, new, 1))


FLAG = f"set_source_files_properties({SOURCES[1]} PROPERTIES COMPILE_OPTIONS -Wundef)"
CPP = {source for source in SOURCES if source.endswith(".cpp")}
# What is edited, and the files that have to be checked again.
CHANGES = {
    "comment": (SOURCES[0], "}", "} // text", {SOURCES[0]}),
    "header": ("interface/sample.h", "once", "once\n// text", set(SOURCES)),
    "flag": ("CMakeLists.txt", "add_library", f"{FLAG}\nadd_library", {SOURCES[1]}),
    "option": (
        "CMakePresets.json",
        '"CMAKE_CXX_CLANG_TIDY": "clang-tidy-cache;clang-tidy-21"',
        '"CMAKE_CXX_CLANG_TIDY": "clang-tidy-cache;clang-tidy-21;--quiet"',
        CPP,
    ),
    "rules": (".clang-tidy", "Threshold: 25", "Threshold: 24", set(SOURCES)),
}


@pytest.mark.parametrize("change", CHANGES)
def test_a_change_is_checked_and_nothing_else(checked, change):
    *what, affected = CHANGES[change]
    edit(*what)
    assert checked() == (affected, 0)
    assert checked() == (set(), 0)


@pytest.mark.parametrize("name", [SOURCES[0], SOURCES[1], "interface/sample.h"])
def test_a_removed_nolint_is_noticed(checked, name):
    macro = "#define TWICE(x) x * 2"
    edit(name, "\n", f"\n{macro}  // NOLINT\n")
    assert checked()[1] == 0
    edit(name, "  // NOLINT", "")
    assert checked()[1] == 1


def test_another_image_has_another_cache(checked, monkeypatch):
    monkeypatch.setenv("NICT_CACHE", str(Path("cache/other").absolute()))
    assert checked() == (set(SOURCES), 0)


def test_an_unknown_cache_is_an_error(checked, monkeypatch):
    monkeypatch.delenv("NICT_CACHE")
    assert checked() == (set(), 2)


def test_a_new_header_that_hides_another_is_noticed(checked):
    """No file that was read before changes. The new one is found first."""
    Path("late").mkdir()
    Path("late/more.h").write_text("#pragma once\n")
    edit("CMakeLists.txt", "add_library", "include_directories(early late)\nadd_library")
    edit(SOURCES[0], "#include", "#include <more.h>\n#include")
    assert checked() == (set(SOURCES), 0)
    Path("early").mkdir()
    Path("early/more.h").write_text("#pragma once\n")
    assert checked() == ({SOURCES[0]}, 0)


def test_a_header_that_is_only_asked_for_is_noticed(checked):
    question = '#if __has_include("asked.h")\nint asked(int value);\n#endif\n#include'
    edit(SOURCES[1], "#include", question)
    assert checked() == ({SOURCES[1]}, 0)
    Path("asked.h").write_text("#pragma once\n")
    assert checked() == ({SOURCES[1]}, 0)


def test_a_header_that_only_clang_tidy_reads_is_noticed(checked):
    Path("analysis.h").write_text("#pragma once\n")
    edit(
        SOURCES[0], "#include", '#ifdef __clang_analyzer__\n#include "analysis.h"\n#endif\n#include'
    )
    assert checked() == ({SOURCES[0]}, 0)
    Path("analysis.h").write_text("#pragma once\n// text\n")
    assert checked() == ({SOURCES[0]}, 0)


def test_a_new_date_alone_changes_nothing(checked):
    for source in SOURCES:
        os.utime(source, (0, 0))
    assert checked() == (set(), 0)


def test_a_finding_is_reported_until_it_is_gone(checked):
    edit(SOURCES[0], CLEAN, FAULT)
    assert checked() == ({SOURCES[0]}, 1)
    assert checked() == ({SOURCES[0]}, 1)
    edit(SOURCES[0], FAULT, CLEAN)
    assert checked() == (set(), 0)


def test_the_job_for_all_files_reuses_nothing(checked):
    assert checked("tidy") == (set(SOURCES), 0)


def test_results_that_are_not_used_any_more_are_removed(checked):
    edit("interface/sample.h", "once", "once\n// text")
    for path in tidy.entries(Path("cache")):
        os.utime(path, (0, 0))
    assert checked() == (set(SOURCES), 0)
    assert len(tidy.entries(Path("cache"))) == len(SOURCES)
