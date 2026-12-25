"""The job `static` accepts a small program and rejects each fault that it exists
for, in the intended check and in no other one. The program is not firmware: it
has the names of four modules and does nothing useful."""

import shutil

import pytest

from nict import jobs, structure
from nict.results import State

BUILD = """\
cmake_minimum_required(VERSION 4.2)
project(sample LANGUAGES C CXX)
set(CMAKE_C_STANDARD 23)
set(CMAKE_C_EXTENSIONS OFF)
add_library(firmware firmware/hal.c firmware/trace.c firmware/health.c firmware/core.c)
target_include_directories(firmware PRIVATE ${CMAKE_SOURCE_DIR} firmware)
target_compile_options(firmware PRIVATE
    -Wall -Wextra -Werror -Wconversion -Wshadow -Wsign-conversion -Wundef -Wvla
    -Wmissing-prototypes -Wswitch-enum -Wcast-align -Wimplicit-fallthrough -ffreestanding)
"""
TABLE = """\
| Module | Owns |
| --- | --- |
| `hal` | a |
| `trace` | b |
| `health` | c |
| `core` | d |
"""
FILES = {
    "firmware/hal.h": """\
#pragma once
#include <stdint.h>
uint32_t hal_get(uint32_t offset);
void hal_put(uint32_t offset, uint32_t value);
uint32_t hal_half(uint32_t value);
""",
    "firmware/hal.c": """\
#include "hal.h"
#include "interface/firmware_port.h"
#include "interface/registers.h"
static uint32_t place(uint32_t offset) { return (uint32_t)REGISTER_BASE + offset; }
uint32_t hal_get(uint32_t offset) { return device_read32(place(offset)); }
void hal_put(uint32_t offset, uint32_t value) { device_write32(0x40000000 + offset, value); }
uint32_t hal_half(uint32_t value) { return value / 2; }
""",
    "firmware/trace.h": """\
#pragma once
#include <stdint.h>
uint32_t trace_name(uint32_t index);
""",
    "firmware/trace.c": """\
#include "trace.h"
#include "hal.h"
static const uint32_t numbers[4] = {1, 2, 3, 4};
static const uint32_t *const tables[2] = {numbers, &numbers[1]};
uint32_t trace_name(uint32_t index) { return *tables[index % 2] + hal_half(4) + hal_half(6); }
""",
    "firmware/health.h": """\
#pragma once
#include <stdint.h>
uint32_t health_sum(const uint32_t *values, uint32_t count);
""",
    "firmware/health.c": """\
#include "health.h"
#include "trace.h"
#include "hal.h"
uint32_t health_sum(const uint32_t *values, uint32_t count) {
    uint32_t sum = trace_name(count);
    for (uint32_t i = 0; i < count; ++i) {
        sum += values[i];
    }
    const uint32_t first = hal_get(4);
    if (first == 0) {
        sum += hal_get(8);
    }
    return sum + first;
}
""",
    "firmware/core.c": """\
#include <stddef.h>
#include "health.h"
#include "hal.h"
#include "interface/firmware_port.h"
static struct { uint32_t values[4]; uint32_t sum; } state;
void firmware_start(void) {
    state.sum = 0;
    for (size_t i = 0; i < 4; ++i) {
        state.values[i] = hal_get(0);
    }
}
bool firmware_pass(void) {
    state.sum += health_sum(state.values, 4);
    hal_put(0, state.sum);
    return state.sum != 0;
}
""",
}


@pytest.fixture(scope="module")
def built(tmp_path_factory):
    """The sample, configured and compiled once."""
    root = tmp_path_factory.mktemp("sample")
    (root / "firmware").mkdir()
    (root / "docs/spec").mkdir(parents=True)
    (root / "docs/spec/firmware.md").write_text(TABLE)
    for name in ("standards.md", "toolchain.md"):
        shutil.copy(jobs.ROOT / "docs" / name, root / "docs")
    (root / "CMakeLists.txt").write_text(BUILD)
    shutil.copy(jobs.ROOT / "CMakePresets.json", root)
    shutil.copytree(jobs.ROOT / "interface", root / "interface")
    for name, text in FILES.items():
        (root / name).write_text(text)
    structure.build(root)
    return root


@pytest.fixture
def run(built):
    """Replaces a text in one file and runs the job. The next test starts clean."""

    def with_change(file=None, old="", new=""):
        if file:
            assert FILES[file].count(old) == 1
            (built / file).write_text(FILES[file].replace(old, new))
        return structure.run_static([], built)

    yield with_change
    for name, text in FILES.items():
        (built / name).write_text(text)


def test_a_clean_program(run):
    results = run()
    assert [result.test for result in results] == [
        "W-FWK-01", "W-FWK-02", "W-FWK-03", "W-FWK-04", "cppcheck", "gcc -fanalyzer",
        "adopted rules", "flags",
    ]  # fmt: skip
    assert {result.state for result in results} == {State.PASS}, results


SUM_LOOP = """\
    for (uint32_t i = 0; i < count; ++i) {
        sum += values[i];
    }
"""
FIRST = "    const uint32_t first = hal_get(4);\n"
HALF = "uint32_t hal_half(uint32_t value) { return value / 2; }"
NAME = (
    "uint32_t trace_name(uint32_t index) { return *tables[index % 2] + hal_half(4) + hal_half(6); }"
)

FAULTS = {
    # A second writable object, in every place where one can hide.
    "file-scope-variable": (
        "firmware/core.c", "void firmware_start",
        "[[maybe_unused]] static uint32_t last;\nvoid firmware_start",
        "W-FWK-01", "2 variables that outlive a call: state at firmware/core.c",
    ),
    "used-variable": (
        "firmware/trace.c", NAME,
        "static uint32_t n;\nuint32_t trace_name(uint32_t i) { n += i; return *tables[1] + n; }",
        "W-FWK-01", "2 writable objects instead of one: n in firmware/trace.c",
    ),
    "static-local": (
        "firmware/trace.c", NAME,
        "uint32_t trace_name(uint32_t i) { static uint32_t n;"
        " n += i; return *tables[1] + n; }",
        "W-FWK-01", "2 writable objects instead of one: n.0 in firmware/trace.c",
    ),
    "thread-local": (
        "firmware/trace.c", NAME,
        "thread_local uint32_t n;\n"
        "uint32_t trace_name(uint32_t i) { n += i; return *tables[1] + n; }",
        "W-FWK-01", "2 writable objects instead of one: n in firmware/trace.c",
    ),
    "writable-table": (
        "firmware/trace.c", "*const tables[2]", "*tables[2]",
        "W-FWK-01", "2 variables that outlive a call: state at firmware/core.c:5, tables at",
    ),
    "start-value": (
        "firmware/core.c", "} state;", "} state = {.sum = 1};",
        "W-FWK-01", "firmware/core.c: state has a start value, so it is in .data",
    ),
    # Two accesses in one statement, and addresses outside `hal`.
    "sum": (
        "firmware/health.c", FIRST, "    const uint32_t first = hal_get(4) + hal_get(4);\n",
        "W-FWK-02", "firmware/health.c:9: one statement calls hal_get and hal_get",
    ),
    "two-in-one-declaration": (
        "firmware/health.c", FIRST,
        "    const uint32_t first = hal_get(4), next = hal_get(4);\n    sum += next;\n",
        "W-FWK-02", "firmware/health.c:9: one statement calls hal_get and hal_get",
    ),
    "argument": (
        "firmware/core.c", "hal_put(0, state.sum)", "hal_put(0, hal_get(0))",
        "W-FWK-02", "firmware/core.c:14: one statement calls hal_put and hal_get",
    ),
    "condition": (
        "firmware/health.c", "if (first == 0)", "if (first == 0 && hal_get(4) == hal_get(8))",
        "W-FWK-02", "firmware/health.c:10: one statement calls hal_get and hal_get",
    ),
    "two-in-hal": (
        "firmware/hal.c", HALF,
        HALF + "\nuint32_t hal_both(void);\n"
        "uint32_t hal_both(void) { return hal_get(1) + device_read32(2); }",
        "W-FWK-02", "firmware/hal.c:9: one statement calls hal_get and device_read32",
    ),
    "address": (
        "firmware/trace.c", "{1, 2, 3, 4}", "{1, 2, 3, 0x40031000}",
        "W-FWK-02", "firmware/trace.c:3: the device address 0x40031000 outside hal",
    ),
    "base-outside": (
        "firmware/core.c", "    state.sum = 0;",
        '#include "interface/registers.h"\n    state.sum = (uint32_t)RETAINED_BASE;',
        "W-FWK-02", "firmware/core.c:8: RETAINED_BASE outside hal",
    ),
    "settings-outside": (
        "firmware/core.c", "    state.sum = 0;",
        '#include "interface/settings.h"\n    state.sum = (uint32_t)SETTINGS_BASE;',
        "W-FWK-02", "firmware/core.c:8: SETTINGS_BASE outside hal",
    ),
    "command-outside": (
        "firmware/core.c", "    state.sum = 0;",
        '#include "interface/settings.h"\n    state.sum = (uint32_t)COMMAND_BASE;',
        "W-FWK-02", "firmware/core.c:8: COMMAND_BASE outside hal",
    ),
    "access-outside": (
        "firmware/core.c", "hal_put(0, state.sum);", "device_write32(0, state.sum);",
        "W-FWK-02", "firmware/core.c:14: device_write32 is called outside hal",
    ),
    # Recursion, pointers and allocation.
    "recursion": (
        "firmware/health.c", SUM_LOOP,
        "    if (count > 0) { sum += health_sum(values, count - 1); }\n",
        "W-FWK-03", "cycle of health_sum",
    ),
    "mutual-recursion": (
        "firmware/hal.c", HALF,
        "static uint32_t other(uint32_t v) { return v ? hal_half(v - 1) : 0; }\n"
        "uint32_t hal_half(uint32_t value) { return other(value); }",
        "W-FWK-03", "cycle of firmware/hal.c:other and hal_half",
    ),
    "indirect-call": (
        "firmware/trace.c", NAME,
        "static uint32_t (*const calls[2])(uint32_t) = {hal_half, hal_half};\n"
        "uint32_t trace_name(uint32_t index) { return *tables[1] + calls[index % 2](index); }",
        "W-FWK-03", "firmware/trace.c:6: indirect call in trace_name without a listed target set",
    ),
    "allocator": (
        "firmware/trace.c", NAME,
        "void *malloc(unsigned long size);\nvoid free(void *);\n"
        "uint32_t trace_name(uint32_t index) {\n"
        "    uint32_t *p = malloc(4);\n    if (p == nullptr) { return 0; }\n"
        "    *p = index;\n    hal_put(0, *p);\n    free(p);\n    return *tables[1];\n}",
        "W-FWK-03", "firmware/trace.c: undefined symbol free",
    ),
    "alloca": (
        "firmware/trace.c", NAME,
        "uint32_t trace_name(uint32_t index) {\n"
        "    uint32_t *p = __builtin_alloca(index + 4);\n    p[0] = index;\n"
        "    return *tables[1] + p[0];\n}",
        "W-FWK-03", "firmware/trace.c:6: __builtin_alloca allocates memory",
    ),
    # A module that uses one below it.
    "call-below": (
        "firmware/trace.c", NAME,
        "uint32_t health_sum(const uint32_t *values, uint32_t count);\n"
        "uint32_t trace_name(uint32_t index) { return *tables[index % 2]; }\n"
        "uint32_t trace_sum(void);\nuint32_t trace_sum(void) { return health_sum(numbers, 4); }",
        "W-FWK-04", "firmware/trace.c:8: trace calls health_sum of health, below it",
    ),
    "include-below": (
        "firmware/trace.c", '#include "hal.h"', '#include "hal.h"\n#include "health.h"',
        "W-FWK-04", "firmware/trace.c:3: trace includes health, which is below it",
    ),
    "include-in-a-header": (
        "firmware/hal.h", "#include <stdint.h>", '#include <stdint.h>\n#include "trace.h"',
        "W-FWK-04", "firmware/hal.h:3: hal includes trace, which is below it",
    ),
    # The analyzers.
    "out-of-bounds": (
        "firmware/trace.c", "*tables[index % 2]", "*tables[1] + index + numbers[4]",
        "cppcheck", "Array 'numbers[4]' accessed at index 4",
    ),
    "null-pointer": (
        "firmware/health.c", "    return sum + first;",
        "    const uint32_t *p = nullptr;\n    if (first > 1) { p = values; }\n"
        "    return sum + *p;",
        "gcc -fanalyzer", "analyzer-null-dereference",
    ),
}  # fmt: skip


@pytest.mark.parametrize("fault", FAULTS)
def test_a_fault_is_caught_by_its_check(run, fault):
    file, old, new, check, reason = FAULTS[fault]
    results = {result.test: result for result in run(file, old, new)}
    assert results[check].state is State.FAIL
    assert reason in results[check].reason
    # More than one analyzer may see the same fault, and some faults break a rule too.
    others = {check, "adopted rules"}
    if not check.startswith("W-"):
        others |= {"cppcheck", "gcc -fanalyzer"}
    for name, result in results.items():
        assert result.state is State.PASS or name in others, result


LEGAL = {
    "two-statements": (
        "firmware/health.c", FIRST,
        FIRST + "    const uint32_t next = hal_get(4);\n    sum += next;\n",
    ),
    "same-call-in-a-loop": (
        "firmware/health.c", "sum += values[i];", "sum += hal_get(values[i]);",
    ),
    "constant-table": (
        "firmware/core.c", "void firmware_start",
        "[[maybe_unused]] static constexpr uint32_t kFixed[2] = {1, 2};\nvoid firmware_start",
    ),
    "parentheses": ("firmware/core.c", "hal_put(0,", "(hal_put)(0,"),
}  # fmt: skip


@pytest.mark.parametrize("change", LEGAL)
def test_a_legal_neighbor_passes(run, change):
    results = run(*LEGAL[change])
    assert {result.state for result in results} == {State.PASS}, results


def test_a_listed_target_set(run, built):
    file, old, new, _, _ = FAULTS["indirect-call"]
    run(file, old, new)
    sources = structure.firmware_sources(built)
    listed = {"trace_name": frozenset({"hal_half"})}
    assert list(structure.call_problems(sources, listed)) == []
    recursive = {"trace_name": frozenset({"health_sum"})}
    assert list(structure.call_problems(sources, recursive)) == [
        "cycle of health_sum and trace_name"
    ]


def test_without_firmware_there_is_no_verdict(tmp_path):
    shutil.copy(jobs.ROOT / "CMakePresets.json", tmp_path)
    (tmp_path / "CMakeLists.txt").write_text(
        "cmake_minimum_required(VERSION 4.2)\nproject(sample LANGUAGES C CXX)\n"
    )
    results = structure.run_static(["W-FWK-01", "W-FWK-03"], tmp_path)
    assert [(r.test, r.state, r.reason) for r in results] == [
        (row, State.ERROR, "NOT_RUN: there is no CMake library firmware")
        for row in ("W-FWK-01", "W-FWK-03")
    ]
    assert structure.run_static(["W-FWK-05"], tmp_path)[0].state is State.ERROR


def test_an_unknown_module(run, built):
    (built / "firmware/extra.h").write_text("")
    results = {result.test: result for result in run()}
    (built / "firmware/extra.h").unlink()
    assert results["W-FWK-04"].reason == (
        "firmware/extra.h: no module of this name in the specification"
    )


def test_the_modules_of_the_specification():
    text = (jobs.ROOT / "docs/spec/firmware.md").read_text()
    order = structure.module_order(text)
    assert (order[0], order[-1], len(order)) == ("hal", "core", 13)


@pytest.mark.parametrize(
    ("old", "new", "problem"),
    [
        (" -Wvla", "", "compiled without -Wvla"),
        ("-ffreestanding", "-ffreestanding -Wno-shadow", "compiled with -Wno-shadow"),
        ("-Werror", "-Werror -w", "compiled with -w"),
    ],
)
def test_a_missing_flag(built, old, new, problem):
    assert BUILD.count(old) == 1
    (built / "CMakeLists.txt").write_text(BUILD.replace(old, new))
    results = {result.test: result for result in structure.run_static([], built)}
    (built / "CMakeLists.txt").write_text(BUILD)
    assert results["flags"].reason == f"firmware/hal.c: {problem}"
    assert all(r.state is State.PASS for name, r in results.items() if name != "flags")
