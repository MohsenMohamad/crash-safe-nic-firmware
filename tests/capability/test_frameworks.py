"""CAP-08 and CAP-09."""

import os
import signal
from pathlib import Path

import pytest

CMAKE_PROJECT = """\
cmake_minimum_required(VERSION 4.2)
project(sample LANGUAGES CXX)
enable_testing()
find_package(GTest REQUIRED)
include(GoogleTest)
add_executable(sample sample.cpp)
target_link_libraries(sample GTest::gtest_main)
gtest_discover_tests(sample)
"""
GOOGLE_TESTS = """\
#include <gtest/gtest.h>
TEST(Sample, Passes) { EXPECT_EQ(1 + 1, 2); }
TEST(Sample, Fails) { EXPECT_EQ(1 + 1, 3); }
TEST(Sample, Skips) { GTEST_SKIP(); }
"""


def test_cap_08_ctest_and_googletest(tool, tmp_path):
    (tmp_path / "CMakeLists.txt").write_text(CMAKE_PROJECT)
    (tmp_path / "sample.cpp").write_text(GOOGLE_TESTS)
    configured = tool("cmake", "-G", "Ninja", "-B", "build", "-DCMAKE_CXX_COMPILER=g++-15")
    assert configured.returncode == 0, configured.stdout
    built = tool("cmake", "--build", "build")
    assert built.returncode == 0, built.stdout

    ctest = ["ctest", "--test-dir", "build", "--output-on-failure"]
    assert tool(*ctest, "-R", "Passes").returncode == 0
    failing = tool(*ctest, "-R", "Fails")
    assert failing.returncode == 8
    assert "Which is: 2" in failing.stdout
    empty = tool(*ctest, "-R", "NoSuchTest", "--no-tests=error")
    assert empty.returncode != 0
    assert "No tests were found" in empty.stdout

    # Known limits. The job runner counts results because of them.
    assert tool("build/sample", "--gtest_filter=NoSuchTest").returncode == 0
    assert tool(*ctest, "-R", "Skips").returncode == 0


PYTEST_SAMPLE = f"""\
import os
import time
import pytest

def test_passes():
    assert 1 + 1 == 2

@pytest.mark.skip
def test_skips():
    pass

@pytest.mark.skipif("CAP_KILL" not in os.environ, reason="ends the worker")
def test_kills_its_worker():
    os.kill(os.getpid(), {int(signal.SIGKILL)})

@pytest.mark.skipif("CAP_HANG" not in os.environ, reason="hangs")
@pytest.mark.timeout(1)
def test_hangs():
    time.sleep(60)
"""


def test_cap_09_pytest_xdist_timeout(tool, tmp_path):
    (tmp_path / "test_sample.py").write_text(PYTEST_SAMPLE)
    config = Path("pyproject.toml").absolute()
    run = ["python3", "-m", "pytest", "-c", config, "--rootdir", tmp_path, "test_sample.py"]

    assert tool(*run, "-k", "passes").returncode == 0
    assert tool(*run, "-n", "2", "-k", "passes").returncode == 0

    empty = tool(*run, "-k", "no_such_test")
    assert empty.returncode == 5

    killed = tool(*run, "-n", "2", "-k", "kills", env={**os.environ, "CAP_KILL": "1"})
    assert killed.returncode == 1
    assert "crashed while running" in killed.stdout

    hanging = tool(*run, "-k", "hangs", env={**os.environ, "CAP_HANG": "1"})
    assert hanging.returncode == 1
    assert "Timeout (>1.0s)" in hanging.stdout

    # A known limit. The job runner counts results because of it.
    assert tool(*run, "-k", "skips").returncode == 0

    (tmp_path / "test_marker.py").write_text(
        "import pytest\n@pytest.mark.no_such_marker\ndef test_marked():\n    pass\n"
    )
    marked = tool(*run[:-1], "test_marker.py")
    assert marked.returncode == 2
    assert "'no_such_marker' not found in `markers`" in marked.stdout


@pytest.mark.parametrize("name", ["timeout", "xdist"])
def test_cap_09_plugins_are_loaded(pytestconfig, name):
    assert pytestconfig.pluginmanager.hasplugin(name)
