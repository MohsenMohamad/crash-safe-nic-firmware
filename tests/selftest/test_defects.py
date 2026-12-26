"""The runner of the planted defects reports every way in which a qualification can
go wrong as what it is. Only the intended check that fails first counts."""

import difflib
import re
import shutil

import pytest

from nict import defects, jobs, tables, trace
from nict.results import State

BUILD = """\
cmake_minimum_required(VERSION 4.2)
project(sample LANGUAGES C CXX)
add_compile_options(-ffile-prefix-map=${CMAKE_SOURCE_DIR}=.)
file(WRITE "${CMAKE_BINARY_DIR}/directed-missing.txt" "")
file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/tests/directed")
add_executable(directed_tests main.c)
set_target_properties(directed_tests PROPERTIES RUNTIME_OUTPUT_DIRECTORY tests/directed)
"""
# Stands for the test program: a filter selects one of two tests.
PROGRAM = """\
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// near
static const char *const near_output = "";

// trigger
static const char *const output = "TRIGGER seen\\n";
static const int code = 0;

// end
int main(int argc, char **argv) {
    const char *off = getenv("NICT_CHECK_OFF");
    if (off) { printf("off: %s\\n", off); }
    if (argc > 1 && strstr(argv[1], "Neighbor")) {
        printf("TRIGGER near\\n%s", near_output);
        return near_output[0] != 0;
    }
    if (code < 0) { abort(); }
    printf("%s", output);
    return code;
}
"""
LIST = """\
[X-01]
trigger = "ROW.Trigger"
neighbor = "ROW.Neighbor"
check = "CHK-LOOP"
rule = "LOP-01"
field = "event served"
"""
RIGHT = (
    "CHECK CHK-LOOP | LOP-01 | entry 7 at 900 ns | event served in run 5 | expected a | actual b"
)
LATER = "CHECK CHK-TIME | LOP-05 | entry 9 at 1100 ns | sweep timer | expected a | actual b"


def output(*lines, code=1):
    text = "".join(f"{line}\\n" for line in lines)
    return f'output = "{text}";\nstatic const int code = {code};'


@pytest.fixture
def run(tmp_path):
    """Plants one change of the program as X-01 and runs the qualification."""
    (tmp_path / "main.c").write_text(PROGRAM)
    (tmp_path / "CMakeLists.txt").write_text(BUILD)
    shutil.copy(jobs.ROOT / "CMakePresets.json", tmp_path)
    patches = tmp_path / "tests/defects/stage1"
    patches.mkdir(parents=True)
    (patches.parent / "stage1.toml").write_text(LIST)

    def plant(*changes, context=None):
        changed = PROGRAM
        for old, new in changes:
            assert changed.count(old) == 1
            changed = changed.replace(old, new)
        lines = difflib.unified_diff(
            (context or PROGRAM).splitlines(keepends=True),
            changed.splitlines(keepends=True),
            "a/main.c",
            "b/main.c",
        )
        (patches / "X-01.patch").write_text("".join(lines))
        (result,) = defects.run_defects([], tmp_path)
        assert result.test == "X-01"
        return result

    return plant


QUIET = 'output = "TRIGGER seen\\n";\nstatic const int code = 0;'
NEAR = 'near_output = ""'


def test_a_caught_defect(run, capsys):
    result = run((QUIET, output("TRIGGER seen", RIGHT, LATER)))
    assert result.state is State.PASS, result
    assert f"X-01 caught: {RIGHT} (without CHK-LOOP: CHK-LOOP, CHK-TIME)" in capsys.readouterr().out


IDLE = "NICT_STATE ERROR nothing to judge for "


def test_another_check_may_have_nothing_to_judge(run):
    result = run((QUIET, output("TRIGGER seen", RIGHT, IDLE + "CHK-REG")))
    assert result.state is State.PASS, result


SAME_ENTRY = LATER.replace("entry 9", "entry 7")
WRONG_FIELD = RIGHT.replace("event served", "queues served")
WRONG_RULE = RIGHT.replace("LOP-01", "LOP-02")
OUTCOMES = {
    "missed": ([(QUIET, output("TRIGGER seen", "ok", code=0))], State.FAIL, "ROW.Trigger passes"),
    "no-check": (
        [(QUIET, output("TRIGGER seen", "Expected equality"))],
        State.FAIL, "ROW.Trigger fails, but no check does",
    ),
    "no-trigger": (
        [(QUIET, output("TRIGGER missing", RIGHT))],
        State.ERROR, "the trigger of ROW.Trigger did not happen",
    ),
    "no-verdict": (
        [(QUIET, output("TRIGGER seen", RIGHT, "NICT_STATE ERROR no `closed`"))],
        State.ERROR, "ROW.Trigger has no verdict: no `closed`",
    ),
    "nothing-to-judge": (
        [(QUIET, output("TRIGGER seen", LATER, IDLE + "CHK-LOOP"))],
        State.ERROR, "ROW.Trigger has no verdict: nothing to judge for CHK-LOOP",
    ),
    "nothing-to-judge-for-any-check": (
        [(QUIET, output("TRIGGER seen", IDLE + "CHK-REG"))],
        State.ERROR, "ROW.Trigger has no verdict: nothing to judge for CHK-REG",
    ),
    "other-check-first": (
        [(QUIET, output("TRIGGER seen", LATER, RIGHT))],
        State.FAIL, f"another check failed first: {LATER}",
    ),
    "other-check-at-the-same-entry": (
        [(QUIET, output("TRIGGER seen", RIGHT, SAME_ENTRY))],
        State.FAIL, f"another check failed first: {SAME_ENTRY}",
    ),
    "wrong-field": (
        [(QUIET, output("TRIGGER seen", WRONG_FIELD))],
        State.FAIL, f"another check failed first: {WRONG_FIELD}",
    ),
    "wrong-rule": (
        [(QUIET, output("TRIGGER seen", WRONG_RULE))],
        State.FAIL, f"another check failed first: {WRONG_RULE}",
    ),
    "crash": (
        [(QUIET, output("TRIGGER seen", RIGHT, code=-1))],
        State.FAIL, "ROW.Trigger crashed with code -6",
    ),
    "neighbor": (
        [(QUIET, output("TRIGGER seen", RIGHT)), (NEAR, f'near_output = "{RIGHT}\\n"')],
        State.FAIL, f"the neighbor ROW.Neighbor fails: {RIGHT}",
    ),
    "does-not-build": (
        [("int main(", "int mian(")],
        State.ERROR, "the source with this patch does not build",
    ),
}  # fmt: skip


@pytest.mark.parametrize("outcome", OUTCOMES)
def test_what_does_not_count_as_caught(run, outcome):
    changes, state, reason = OUTCOMES[outcome]
    result = run(*changes)
    assert (result.state, result.reason) == (state, reason)


def test_a_test_that_hangs(run, monkeypatch):
    monkeypatch.setattr(defects, "TEST_TIMEOUT_S", 1)
    result = run(("if (code < 0) { abort(); }", "while (code == 0) { }"))
    assert (result.state, result.reason) == (State.FAIL, "ROW.Trigger did not end")


def test_a_patch_that_no_longer_applies(run):
    old = PROGRAM.replace("// trigger", "// an older line")
    result = run((QUIET, output("TRIGGER seen", RIGHT)), context=old)
    assert result.state is State.ERROR
    assert result.reason.startswith("X-01.patch does not apply")


def test_the_clean_source_must_pass(run, tmp_path):
    (tmp_path / "main.c").write_text(PROGRAM.replace("code = 0", "code = 1"))
    result = run((QUIET, output("TRIGGER seen", RIGHT)))
    assert (result.state, result.reason) == (
        State.ERROR,
        "ROW.Trigger does not pass on the clean source",
    )


def test_masked_checks_are_off(run, tmp_path):
    """The program prints what it was told to leave out."""
    listed = tmp_path / "tests/defects/stage1.toml"
    listed.write_text(LIST + 'masked = "CHK-REG"\n')
    # Only the masked run fails in the intended way.
    result = run(
        ('if (off) { printf("off: %s\\n", off); }',
         f'if (off && !strcmp(off, "CHK-REG")) {{ if (!strstr(argv[1], "Neighbor")) '
         f'{{ printf("TRIGGER seen\\n{RIGHT}\\n"); return 1; }} }}'),
    )  # fmt: skip
    assert result.state is State.PASS, result


READ_BEHIND = [
    ("int main(", "int get(const int *list, int i) { return list[i]; }\n\nint main("),
    ("    if (code < 0)", '    printf("%d", get(calloc(4, 4), atoi("4")));\n    if (code < 0)'),
]
# The place that the list gives, the change, and what comes out.
MEMORY_OUTCOMES = {
    "caught": ("main.c", READ_BEHIND, State.PASS, ""),
    "elsewhere": ("other.c", READ_BEHIND, State.FAIL, "another memory error: SUMMARY: "),
    "missed": (
        "main.c", [(QUIET, QUIET + "\n")],
        State.FAIL, "ROW.Trigger has no memory error, code 0",
    ),
    "other-check-first": (
        "main.c", [(QUIET, output("TRIGGER seen", RIGHT))],
        State.FAIL, f"another check failed first: {RIGHT}",
    ),
}  # fmt: skip


@pytest.mark.parametrize("outcome", MEMORY_OUTCOMES)
def test_a_memory_error_comes_from_the_sanitizer(run, tmp_path, capsys, outcome):
    place, changes, state, reason = MEMORY_OUTCOMES[outcome]
    listed = LIST.replace("CHK-LOOP", "CHK-MEM").replace("LOP-01", "heap-buffer-overflow")
    (tmp_path / "tests/defects/stage1.toml").write_text(listed.replace("event served", place))
    result = run(*changes)
    assert result.state is state, result
    assert result.reason.startswith(reason)
    # The program without sanitizers does not notice it.
    assert ("without CHK-MEM: no other check" in capsys.readouterr().out) == (state is State.PASS)


def test_without_patches_and_without_a_candidate(tmp_path):
    directory = tmp_path / "tests/defects"
    directory.mkdir(parents=True)
    (directory / "stage1.toml").write_text(LIST)
    (missing,) = defects.run_defects([], tmp_path)
    assert (missing.state, missing.reason) == (
        State.ERROR,
        "NOT_RUN: there is no tests/defects/stage1/X-01.patch",
    )
    (unknown,) = defects.run_defects(["X-02"], tmp_path)
    assert (unknown.state, unknown.reason) == (State.ERROR, "no such defect")


@pytest.mark.parametrize(("stage", "count"), [(1, 15), (2, 62)])
def test_the_list_of_a_stage(stage, count):
    directory = jobs.ROOT / "docs/verification"
    listed = defects.defects_up_to(stage, jobs.ROOT / defects.DIRECTORY)
    rows = tables.rows(stage, "detectors.md", core_only=False, directory=directory)
    detectors = trace.detector_checks(directory)
    assert defects.problems_of_the_list(listed, detectors, rows) == []
    assert len(listed) == count
    text = (directory / "detectors.md").read_text()
    levels = {row[0]: row[7] for row in tables.markdown_rows(text, ("ID", "Set", "Stage"))}
    in_batches = {
        name for name, defect in listed.items() if defect.in_batches or defect.is_of_random_host
    }
    assert in_batches == {name for name in listed if "L4" in levels[name]}
    # Every test that it names exists.
    source = "".join(p.read_text() for p in (jobs.ROOT / "tests/directed").glob("*.cpp"))
    for defect in listed.values():
        for test in (defect.trigger, defect.neighbor):
            if test and defect.is_witnessed:
                suite, name = (part.split("/") for part in test.split("."))
                assert re.search(rf"TEST(_[FP])?\({suite[-1]},\s*{name[0]}\)", source), test
        assert defect.neighbor or defect.is_structural


OVER = "CHK-COST | LOP-04 | {} | expected: at most 100.00 µs | actual: 130.00 µs | 1 of them"
COSTLY = defects.Defect(
    name="X-01",
    stage=2,
    trigger="rv32 a",
    neighbor="rv32 b",
    check="CHK-COST",
    places=(("LOP-04", "MBOX pass, MB_STATE 0x140001"),),
)


@pytest.mark.parametrize("code", [0, 1])
def test_a_pass_over_its_limit_is_caught(code):
    """Shown is enough, because the limit is not in force before the new firmware."""
    found = OVER.format("MBOX pass, MB_STATE 0x140001")
    assert defects.judge_cost(COSTLY, defects.Run(code=code, output=f"  - {found}\n")) == found


@pytest.mark.parametrize(
    ("code", "output", "said"),
    [
        (0, "rv32: 2 PASS", "no pass over its limit"),
        (1, "FAIL rv32: accesses of a: CHK-DIFF | a difference", "another check"),
        (2, "ERROR", "another check"),
        (0, OVER.format("MBOX pass, MB_STATE 0x0"), "another pass"),
        (0, OVER.format("CTRL pass").replace("LOP-04", "STA-02"), "another pass"),
    ],
)
def test_any_other_result_of_a_costly_defect_is_a_miss(code, output, said):
    with pytest.raises(defects.MissedError, match=said):
        defects.judge_cost(COSTLY, defects.Run(code=code, output=output))


def test_a_neighbor_over_its_limit_fails():
    defects.judge_cheap("rv32 b", defects.Run(code=0, output="rv32 b: 2 PASS"))
    for run in (defects.Run(code=1, output=""), defects.Run(code=0, output=OVER.format("x"))):
        with pytest.raises(defects.MissedError):
            defects.judge_cheap("rv32 b", run)
