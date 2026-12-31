"""AUT-49: the jobs `sanitize-<n>` leave no directory out, and each reports its failures."""

import shutil

import pytest

from nict import jobs, random_host, sanitize, tables
from nict.results import Result, State, exit_code

OWNERS = {
    "tests/directed": sanitize.ROWS,
    "tests/rehearsal": sanitize.REHEARSALS,
    "tests/rv32": sanitize.REHEARSALS,
    "tests/checks": sanitize.OTHERS,
    "tests/directed_later": sanitize.OTHERS,
    "host": sanitize.OTHERS,
    "host/tests": sanitize.OTHERS,
}
DIRECTORY = """\
add_executable({name} main.c)
add_test(NAME {name} COMMAND {name})
"""
PASSES = "int main(void) { return 0; }\n"
FAILS = "int main(void) { return 1; }\n"
# One read behind the end, which only a sanitizer notices.
OVERFLOW = """\
int main(int count, char **) {
    int values[4] = {0};
    return values[count + 3];
}
"""


def program(directory):
    return directory.replace("/", "_")


@pytest.fixture
def project(tmp_path, monkeypatch):
    lines = ["cmake_minimum_required(VERSION 4.2)", "project(sample LANGUAGES C CXX)"]
    lines += ["enable_testing()", *(f"add_subdirectory({name})" for name in OWNERS)]
    (tmp_path / "CMakeLists.txt").write_text("\n".join(lines))
    shutil.copy(jobs.ROOT / "CMakePresets.json", tmp_path)
    for name in OWNERS:
        (tmp_path / name).mkdir(parents=True, exist_ok=True)
        (tmp_path / name / "CMakeLists.txt").write_text(DIRECTORY.format(name=program(name)))
        (tmp_path / name / "main.c").write_text(PASSES)
    monkeypatch.setattr(jobs, "missing_rows", lambda _: [Result(test="rows", state=State.PASS)])
    monkeypatch.setattr(
        random_host, "run_set", lambda *_: [Result(test="change set", state=State.PASS)]
    )
    monkeypatch.chdir(tmp_path)
    return tmp_path


def names(results):
    return [result.test for result in results if ": " not in result.test]


def test_ci_runs_all_parts():
    assert set(sanitize.PARTS) <= set(tables.listed_jobs())


@pytest.mark.usefixtures("project")
def test_every_test_runs_in_exactly_one_part():
    ran = {part: jobs.run_job(part, []) for part in sanitize.PARTS}
    assert {exit_code(results) for results in ran.values()} == {0}
    expected = {
        part: [program(name) for name, owner in OWNERS.items() if owner == part] for part in ran
    }
    expected[sanitize.ROWS].append("rows")
    expected[sanitize.OTHERS].append("change set")
    for part, results in ran.items():
        assert sorted(names(results)) == sorted(expected[part])
    whole = names(jobs.run_job("sanitize", []))
    assert sorted(whole) == sorted(names([item for results in ran.values() for item in results]))


@pytest.mark.parametrize("fault", [FAILS, OVERFLOW, "no program"])
@pytest.mark.parametrize("directory", ["tests/directed", "tests/rehearsal", "host/tests"])
def test_a_failure_fails_the_part_with_the_directory(project, directory, fault):
    (project / directory / "main.c").write_text(fault)
    assert {part: exit_code(jobs.run_job(part, [])) for part in sanitize.PARTS} == {
        part: int(part == OWNERS[directory]) for part in sanitize.PARTS
    }


def test_a_program_that_was_not_built_does_not_pass(project):
    text = DIRECTORY.format(name="tests_rv32").replace(" main", " EXCLUDE_FROM_ALL main")
    (project / "tests/rv32/CMakeLists.txt").write_text(text)
    results = jobs.run_job(sanitize.REHEARSALS, [])
    assert "tests_rv32" in [result.test for result in results if result.state is not State.PASS]


def test_a_test_that_runs_elsewhere_is_not_left_out(project):
    with (project / "tests/rv32/CMakeLists.txt").open("a") as file:
        file.write("add_test(NAME elsewhere COMMAND true WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})")
    ran = {part: names(jobs.run_job(part, [])) for part in sanitize.PARTS}
    assert [part for part in ran if "elsewhere" in ran[part]] == [sanitize.OTHERS]


def test_a_part_without_a_directory_is_an_error(project):
    (project / "CMakeLists.txt").write_text(
        "cmake_minimum_required(VERSION 4.2)\nproject(sample LANGUAGES C)\nenable_testing()\n"
        "add_subdirectory(host)\n"
    )
    [*_, result] = jobs.run_job(sanitize.ROWS, [])
    assert result.state is State.ERROR
    assert result.reason == "sanitize-1 has no directory to test"
