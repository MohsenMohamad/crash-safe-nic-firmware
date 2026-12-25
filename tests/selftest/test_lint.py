"""The checks of the lint job that are written in this project."""

import pytest

from nict import tables
from nict.lint import broken_links, version_differences, workflow_problems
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
    assert len(tables.core_rows(8)) == 131 + 64
