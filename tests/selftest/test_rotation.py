"""The property NIC_ROTATION of the target `firmware` chooses the rule of LOP-02 for the
real card (docs/plan.md, Computing time). Any value but 4 gives no verdict."""

import shutil
import subprocess

import pytest

from nict import jobs
from nict.results import State

PROJECT = """\
cmake_minimum_required(VERSION 4.2)
project(sample LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 23)
add_library(project_flags INTERFACE)
add_library(firmware INTERFACE)
{properties}
include(host/checks/rotation.cmake)
file(WRITE main.cpp [[
#include <iostream>
#include "host/checks/spec.hpp"
int main() {{ std::cout << nic::checks::spec::rotating_every(); }}
]])
add_executable(chosen main.cpp)
target_include_directories(chosen PRIVATE ${{CMAKE_SOURCE_DIR}})
target_link_libraries(chosen PRIVATE firmware_rotation)
"""


@pytest.fixture
def configure(tmp_path, monkeypatch):
    def run(properties):
        for part in ("host/checks", "interface"):
            shutil.copytree(jobs.ROOT / part, tmp_path / part)
        (tmp_path / "CMakeLists.txt").write_text(PROJECT.format(properties=properties))
        monkeypatch.chdir(tmp_path)
        command = ["cmake", "-G", "Ninja", "-B", "build", "-DCMAKE_CXX_COMPILER=g++-15"]
        return jobs.check("sample: configure", command)

    return run


@pytest.mark.parametrize(
    ("properties", "every"),
    [("", "16"), ("set_target_properties(firmware PROPERTIES NIC_ROTATION 4)", "4")],
)
def test_the_firmware_chooses_its_rule(configure, tmp_path, properties, every):
    assert configure(properties).state is State.PASS
    subprocess.run(["cmake", "--build", "build"], check=True)
    assert subprocess.check_output(["build/chosen"], text=True) == every
    assert (tmp_path / "build/firmware-rotation.txt").read_text() == every


@pytest.mark.parametrize("value", ["16", "5", "0", "FALSE", '""'])
def test_any_other_value_gives_no_verdict(configure, value):
    result = configure(f"set_target_properties(firmware PROPERTIES NIC_ROTATION {value})")
    assert result.state is State.ERROR
