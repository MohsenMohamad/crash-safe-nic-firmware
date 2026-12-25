"""AUT-45: the jobs `tidy-<n>` leave no file out, and each of them reports a finding."""

import shutil

import pytest

from nict import jobs, tables, tidy
from nict.results import InfrastructureError, State, exit_code

PARTS = ["tidy-1", "tidy-2", "tidy-3"]
# Enough names for each part to get one of both languages.
SOURCES = [f"file{number}.{kind}" for number in range(6) for kind in ("c", "cpp")]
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
