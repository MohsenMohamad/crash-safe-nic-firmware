"""The checks of the lint job that are written in this project."""

import pytest

from nict import jobs, tables
from nict.lint import (
    SHORT_RUN,
    broken_links,
    header_differences,
    settings_differences,
    specified_constants,
    specified_settings,
    version_differences,
    workflow_problems,
)
from nict.results import InfrastructureError

TABLE = """\
| Tool | Version | Purpose | Why |
| --- | --- | --- | --- |
| Clang, clang-tidy | 21.1.8 | Lint | Default |
| pytest, xdist | 9.0.2, 3.8.0 | Tests | Default |
| Guest kernel | 6.8.0-163 from Ubuntu 24.04 | Driver | Stock |
| ruff | 0.17.8 | Lint | Not in the archive |

Snapshot `20261224T000000Z`.
"""
PINS = """\
[image]
snapshot = "20261224T000000Z"
[tools]
"Clang" = { version = "21.1.8" }
"clang-tidy" = { version = "21.1.8" }
"pytest" = { version = "9.0.2" }
"xdist" = { version = "3.8.0" }
"Guest kernel" = { version = "6.8.0-163" }
"ruff" = { version = "0.17.8" }
[pypi]
ruff = { version = "0.17.8" }
"""


def test_equal_version_lists_are_accepted():
    assert list(version_differences(TABLE, PINS)) == []


@pytest.mark.parametrize(
    ("old", "new", "problem"),
    [
        ('"xdist" = { version = "3.8.0" }', '"xdist" = { version = "3.8.1" }', "xdist:"),
        ('"pytest" = { version = "9.0.2" }\n', "", "pytest:"),
        ("[pypi]", '"extra" = { version = "1" }\n[pypi]', "extra:"),
        (
            '\nruff = { version = "0.17.8"',
            '\nruff = { version = "0.17.9"',
            "ruff: installed 0.17.9",
        ),
        ("20261224", "20261225", "the document does not name the snapshot"),
    ],
    ids=["changed", "missing", "added", "installed-other", "snapshot"],
)
def test_a_different_version_is_reported(old, new, problem):
    assert PINS.count(old) == 1
    problems = list(version_differences(TABLE, PINS.replace(old, new)))
    assert len(problems) == 1
    assert problems[0].startswith(problem)


def test_document_links(tmp_path):
    (tmp_path / "a.md").write_text(
        "# One `rule`: two, three\n[ok](b.md) [ok](b.md#top-2) [ok](#one-rule-two-three)\n"
        "[ok](https://example.com/x)\n```\n[code](missing.md)\n```\n"
        "[bad](missing.md) [bad](b.md#nothing)\n"
    )
    (tmp_path / "b.md").write_text("# Top\n## Top 2\n")
    assert list(broken_links(tmp_path, ["a.md", "b.md"])) == [
        "a.md: missing.md: no such file",
        "a.md: b.md#nothing: no such heading",
    ]


WORKFLOW = """\
jobs:
  lint:
    steps:
      - run: ci/run.sh lint
  gate:
    if: always()
    needs: [lint]
    steps:
      - run: ci/run.sh gate
"""


def test_a_complete_workflow_is_accepted():
    assert list(workflow_problems(WORKFLOW, ["lint"])) == []


@pytest.mark.parametrize(
    ("old", "new", "problem"),
    [
        ("ci/run.sh lint", "ci/run.sh lint || true", "lint: no step"),
        ("needs: [lint]", "needs: []", "gate: does not wait for lint"),
        ("if: always()", "if: success()", "gate: must run always"),
        ("  lint:\n", "  lint:\n    continue-on-error: true\n", "lint: continue-on-error"),
        ("  lint:\n", "  lint:\n    if: false\n", "lint: a condition"),
    ],
    ids=["masked-exit-code", "not-awaited", "gate-can-skip", "continue-on-error", "job-can-skip"],
)
def test_a_workflow_that_can_hide_a_failure_is_reported(old, new, problem):
    problems = list(workflow_problems(WORKFLOW.replace(old, new, 1), ["lint"]))
    assert len(problems) == 1
    assert problems[0].startswith(problem)


@pytest.mark.parametrize(
    ("condition", "code_jobs", "problems"),
    [
        (SHORT_RUN, ["lint"], []),
        (SHORT_RUN, [], ["lint: a condition can skip it"]),
        (f"{SHORT_RUN} && false", ["lint"], ["lint: a condition can skip it"]),
        ("needs.image.outputs.passed != 'true'", ["lint"], ["lint: a condition can skip it"]),
    ],
)
def test_only_the_condition_of_the_short_run_is_accepted(condition, code_jobs, problems):
    workflow = WORKFLOW.replace("  lint:\n", f'  lint:\n    if: "{condition}"\n', 1)
    assert list(workflow_problems(workflow, ["lint"], code_jobs)) == problems


def test_a_listed_job_without_workflow_is_reported():
    problems = list(workflow_problems(WORKFLOW, ["lint", "gcc"]))
    assert problems == ["gcc: not in the workflow", "gate: does not wait for gcc"]


def test_core_rows_of_a_stage(tmp_path):
    header = "| ID | Set | Stage | Rules |\n| --- | --- | ---: | --- |\n"
    (tmp_path / "witnesses.md").write_text(
        header + "| W-1 | C | 0 | A |\n| W-2 | E | 0 | A |\n| W-3 | C | 2 | A |\n"
    )
    (tmp_path / "detectors.md").write_text(header + "| D-1 | C | X | A |\n| D-2 | C | 1 | A |\n")
    assert tables.core_rows(0, tmp_path) == ["W-1"]
    assert tables.core_rows(2, tmp_path) == ["W-1", "W-3", "D-2"]
    (tmp_path / "detectors.md").write_text("no table\n")
    with pytest.raises(InfrastructureError):
        tables.core_rows(0, tmp_path)


def test_core_rows_of_the_repository():
    """The sizes that docs/verification/plan.md states, without the image update."""
    assert tables.core_rows(0) == []
    assert len(tables.core_rows(8)) == 147 + 69


def test_the_register_header_equals_the_specification():
    specification = (jobs.ROOT / "docs/spec/device-interface.md").read_text()
    header = (jobs.ROOT / "interface/registers.h").read_text()
    assert list(header_differences(header, specification)) == []
    # Read by hand from the tables: a row of its own, a shared row, a queue register,
    # a table register, an event.
    specified = specified_constants(specification)
    expected = {
        "REG_WDOG_FEED": 0x24,
        "REG_FEAT_DRIVER_HIGH": 0x74,
        "REG_Q_AGE_US": 0x24,
        "REG_TBL_OLDEST": 0x108,
        "EVENT_LINK": 7,
        "RETAINED_SIZE": 8192,
    }
    assert {name: specified[name] for name in expected} == expected


@pytest.mark.parametrize(
    ("old", "new", "problem"),
    [
        ("REG_TIME_S = 0x018", "REG_TIME_S = 0x01C",
         "REG_TIME_S: header 0x1c, specification 0x18"),
        ("REG_Q_RATE = 0x14", "REG_Q_RATE = 0x18", "REG_Q_RATE: header 0x18, specification 0x14"),
        ("EVENT_HOST = 1", "EVENT_HOST = 2", "EVENT_HOST: header 0x2, specification 0x1"),
        ("EVENT_COUNT = 8", "EVENT_COUNT = 9", "EVENT_COUNT: header 0x9, specification 0x8"),
        ("REG_PANIC =", "REG_PANICS =", "REG_PANICS: not in the tables of the specification"),
        ("REG_PANIC = 0x02C", "REG_PANIC = 0x028 + 4",
         "REG_PANIC = 0x028 + 4: not a name with a number"),
        ("REG_PANIC = 0x02C,", "REG_PANIC = 0x02C, REG_PANIC = 0x02C,",
         "REG_PANIC: more than once"),
        ("#include <stdint.h>", "#include <stdint.h>\n#define REG_X 1",
         "not read by this check: #define"),
        ("enum : uint32_t", "enum", "the header has no constants"),
    ],
)  # fmt: skip
def test_a_wrong_register_header_is_reported(old, new, problem):
    specification = (jobs.ROOT / "docs/spec/device-interface.md").read_text()
    header = (jobs.ROOT / "interface/registers.h").read_text()
    assert old in header
    assert problem in list(header_differences(header.replace(old, new), specification))


def test_the_settings_header_equals_the_specification():
    specification = (jobs.ROOT / "docs/spec/device-interface.md").read_text()
    header = (jobs.ROOT / "interface/settings.h").read_text()
    assert list(settings_differences(header, specification)) == []
    # Read by hand from the tables.
    specified = specified_settings(specification)
    expected = {
        "COMMAND_BASE": 0x40010000,
        "COMMAND_SIZE": 4096,
        "SET_MAC_HIGH": 0x00C,
        "SET_RSS_KEY": 0x020,
        "SET_COALESCING_STRIDE": 8,
        "SET_MAX_USECS": 4,
        "SET_MULTICAST": 0x480,
    }
    assert {name: specified[name] for name in expected} == expected
    unknown = specification.replace("| RSS hash types |", "| Hash types |")
    with pytest.raises(InfrastructureError, match="unknown row: Hash types"):
        specified_settings(unknown)


@pytest.mark.parametrize(
    ("old", "new", "problem"),
    [
        ("SETTINGS_BASE = 0x40001000", "SETTINGS_BASE = 0x40002000",
         "SETTINGS_BASE: header 0x40002000, specification 0x40001000"),
        ("SET_UNICAST_COUNT = 0x010", "SET_UNICAST_COUNT = 0x014",
         "SET_UNICAST_COUNT: header 0x14, specification 0x10"),
        ("SET_FILTER_STRIDE = 0x8", "SET_FILTER_STRIDE = 0x6",
         "SET_FILTER_STRIDE: header 0x6, specification 0x8"),
        ("    SET_VLAN = 0x200,\n", "", "SET_VLAN: missing in the header"),
        ("SET_VLAN =", "SET_VLANS =", "SET_VLANS: not in the tables of the specification"),
    ],
)  # fmt: skip
def test_a_wrong_settings_header_is_reported(old, new, problem):
    specification = (jobs.ROOT / "docs/spec/device-interface.md").read_text()
    header = (jobs.ROOT / "interface/settings.h").read_text()
    assert old in header
    assert problem in list(settings_differences(header.replace(old, new), specification))
