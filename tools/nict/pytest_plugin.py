"""Marks tests that ended without a verdict, so that the job can tell a lost
guest or tool from a failed check (AUT-32)."""

from collections.abc import Generator

import pytest

from nict.results import STATE_PROPERTY, InfrastructureError, State


@pytest.hookimpl(wrapper=True)
def pytest_runtest_makereport(
    item: pytest.Item, call: pytest.CallInfo[None]
) -> Generator[None, pytest.TestReport, pytest.TestReport]:
    report = yield
    if report.when == "call" and call.excinfo is not None and _no_verdict(call.excinfo.value):
        # The report of the teardown copies the properties of the item, and that
        # copy enters the JUnit file.
        item.user_properties.append((STATE_PROPERTY, State.ERROR))
    return report


def _no_verdict(error: BaseException) -> bool:
    # The limit of a whole test is an ERROR, the limit of one step is a FAIL.
    timed_out = isinstance(error, pytest.fail.Exception) and str(error).startswith("Timeout (>")
    return timed_out or isinstance(error, InfrastructureError)
