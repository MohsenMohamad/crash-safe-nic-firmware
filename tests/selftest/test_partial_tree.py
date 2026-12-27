"""The rows of stage 1 in trees that are not finished: nothing to run on, only the
firmware, only the device model and the machine, or all of them without the patches
of the qualification. Each tree is built here from stand-ins that only compile and
link. So the result does not depend on what this repository already contains."""

import json
import shutil
import subprocess

import pytest

from nict import directed, jobs, structure, tables
from nict.results import State, exit_code

TOP = """\
cmake_minimum_required(VERSION 4.2)
project(sample LANGUAGES C CXX)
set(CMAKE_C_STANDARD 23)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_CXX_STANDARD 23)
include_directories(${CMAKE_SOURCE_DIR})
enable_testing()
add_library(checks INTERFACE)
"""
# Each part with its files. The machine calls the firmware and the firmware calls
# the machine, from different objects, so the order of linking matters.
PARTS = {
    "firmware": {
        "firmware/CMakeLists.txt": "add_library(firmware STATIC core.c hal.c)\n",
        "firmware/hal.h": "#pragma once\n#include <stdint.h>\nuint32_t hal_get(void);\n",
        "firmware/hal.c": """\
#include "hal.h"
#include "interface/firmware_port.h"
uint32_t hal_get(void) { return device_read32(0x40000000); }
""",
        "firmware/core.c": """\
#include "hal.h"
#include "interface/firmware_port.h"
static uint32_t state;
void firmware_start(void) { state = hal_get(); }
bool firmware_pass(void) { return state != 0; }
""",
    },
    "model": {
        "model/CMakeLists.txt": "add_library(model STATIC device.cpp)\n",
        "model/device.cpp": "int stand_in_device() { return 1; }\n",
    },
    "machine": {
        "machine/CMakeLists.txt": "add_library(machine STATIC machine.cpp access.cpp)\n"
        "target_link_libraries(machine PUBLIC model)\n",
        "machine/machine.cpp": """\
#include "interface/firmware_port.h"
int stand_in_machine() { firmware_start(); return 1; }
""",
        "machine/access.cpp": """\
#include "interface/firmware_port.h"
uint32_t device_read32(uint32_t) { return 1; }
""",
    },
}
TREES = {
    "nothing": [],
    "firmware": ["firmware"],
    "model-and-machine": ["model", "machine"],
    "not-qualified": ["firmware", "model", "machine"],
}
ROW_TESTS = """\
#include <gtest/gtest.h>
int stand_in_device();
int stand_in_machine();
"""
ROW_TEST = """\
TEST({suite}, Row) {{ EXPECT_EQ(stand_in_device() + stand_in_machine(), 2); }}
TEST({suite}, NeighborRow) {{}}
"""


@pytest.fixture
def enter(tmp_path, monkeypatch):
    """Builds a tree and makes it the working directory, as ci/run.sh does."""

    def build(tree):
        for name in ("docs/spec", "docs/verification", "interface"):
            shutil.copytree(jobs.ROOT / name, tmp_path / name)
        for name in (
            "CMakePresets.json",
            "docs/standards.md",
            "docs/toolchain.md",
            "tests/defects/stage1.toml",
            "tests/directed/CMakeLists.txt",
            "tests/directed/part.cmake",
        ):
            (tmp_path / name).parent.mkdir(parents=True, exist_ok=True)
            shutil.copy(jobs.ROOT / name, tmp_path / name)
        parts = TREES[tree]
        for part in parts:
            for name, text in PARTS[part].items():
                (tmp_path / name).parent.mkdir(exist_ok=True)
                (tmp_path / name).write_text(text)
        folders = [*parts, "tests/directed"]
        added = "".join(f"add_subdirectory({folder})\n" for folder in folders)
        (tmp_path / "CMakeLists.txt").write_text(TOP + added)
        # The real list of sources, with one small test and one neighbor for each row.
        for source in (jobs.ROOT / "tests/directed").glob("*.cpp"):
            (tmp_path / "tests/directed" / source.name).write_text("")
        known = directed.rows(1, core_only=False, directory=tmp_path / "docs/verification")
        text = "".join(ROW_TEST.format(suite=row.replace("-", "_")) for row in known)
        (tmp_path / "tests/directed/bench.cpp").write_text(ROW_TESTS + text)
        monkeypatch.chdir(tmp_path)

    return build


def not_run(*missing):
    return f"NOT_RUN: there is no CMake library {', '.join(missing)}"


# What a witness row and a structure row report in each tree. Nothing means PASS.
EXPECTED = {
    "nothing": (not_run("firmware", "model", "machine"), not_run("firmware")),
    "firmware": (not_run("model", "machine"), ""),
    "model-and-machine": (not_run("firmware"), not_run("firmware")),
    "not-qualified": ("", ""),
}


@pytest.mark.parametrize("tree", TREES)
def test_every_core_row_is_named_and_the_stage_stays_open(enter, tree, monkeypatch):
    enter(tree)
    monkeypatch.setattr(jobs, "STAGE_JOBS", {1: ()})
    results = jobs.run_stage(1)
    witness, structural = EXPECTED[tree]
    core = tables.core_rows(1)
    assert {directed.row_of(r.test) or r.test for r in results} == {*core, "GATE-01"}
    for result in results:
        if result.test.startswith(directed.STRUCTURE):
            reason = structural
        elif result.test in core and result.test.startswith(("F-", "M-")):
            reason = f"NOT_RUN: there is no tests/defects/stage1/{result.test}.patch"
        else:
            reason = witness
        state = State.ERROR if reason else State.PASS
        assert (result.state, result.reason) == (state, reason), result
    assert exit_code(results) == 2


@pytest.mark.parametrize("tree", TREES)
def test_every_row_of_directed(enter, tree, monkeypatch):
    enter(tree)
    monkeypatch.setattr(directed, "STAGE", 1)
    results = directed.run_directed([], jobs.run_ctest, jobs.run_process_rows)
    witness, _ = EXPECTED[tree]
    assert {directed.row_of(r.test) or r.test for r in results} == set(
        directed.rows(1, core_only=False)
    )
    assert {result.reason for result in results} == {witness}
    assert exit_code(results) == (2 if witness else 0)


@pytest.mark.parametrize("tree", TREES)
def test_the_structure_rows_need_only_the_firmware(enter, tree):
    enter(tree)
    rows = [f"W-FWK-0{number}" for number in range(1, 5)]
    results = structure.run_static(rows)
    _, structural = EXPECTED[tree]
    assert [(r.test, r.reason) for r in results] == [(row, structural) for row in rows]
    assert exit_code(results) == (2 if structural else 0)


@pytest.mark.parametrize("tree", TREES)
def test_the_jobs_of_ci_have_the_rows_as_soon_as_all_parts_exist(enter, tree):
    enter(tree)
    for preset in ("gcc", "clang", "sanitize"):
        subprocess.run(["cmake", "--preset", preset], check=True)
        listing = subprocess.run(
            ["ctest", "--test-dir", f"build/{preset}", "--show-only=json-v1"],
            check=True,
            capture_output=True,
        )
        # Nothing is built here, so the program stands for its tests.
        tests = [test["name"] for test in json.loads(listing.stdout)["tests"]]
        assert tests == (["directed_tests_NOT_BUILT"] if tree == "not-qualified" else [])
