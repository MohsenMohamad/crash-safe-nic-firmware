"""The job runner writes its reports to one place. Tests that call it run at the
same time, so each of them gets a place of its own."""

import pytest

from nict import jobs


@pytest.fixture(autouse=True)
def own_reports(tmp_path_factory, monkeypatch):
    monkeypatch.setattr(jobs, "REPORTS", tmp_path_factory.mktemp("reports"))
