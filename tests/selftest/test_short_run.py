"""AUT-50: only documents that no job marked `code` reads can change without a full run."""

import shutil
import subprocess

import pytest

from nict import jobs

FILES = {
    "README.md": "Text\n",
    "docs/spec/behavior.md": "Rule\n",
    "docs/timing.md": "Table\n",
    "docs/verification/witnesses.md": "Rows\n",
    "docs/verification/trace.csv": "Rule,Row\n",
    "firmware/loop.c": "int loop;\n",
    "firmware/odd name.md": "Text\n",
}
DOCUMENTS = ("README.md", "docs/spec/behavior.md", "firmware/odd name.md")


def git(root, *arguments):
    subprocess.run(["git", *arguments], cwd=root, check=True, capture_output=True)


def code(root, command):
    script = [root / "ci/code.sh", command]
    return subprocess.run(script, capture_output=True, text=True, check=False)


@pytest.fixture
def repository(tmp_path):
    for name, text in FILES.items():
        (tmp_path / name).parent.mkdir(parents=True, exist_ok=True)
        (tmp_path / name).write_text(text)
    (tmp_path / "ci").mkdir()
    shutil.copy(jobs.ROOT / "ci/code.sh", tmp_path / "ci")
    git(tmp_path, "init")
    git(tmp_path, "add", ".")
    return tmp_path


def hash_of(root):
    git(root, "add", "--all")
    done = code(root, "hash")
    assert done.returncode == 0, done.stderr
    assert len(done.stdout.strip()) == 32
    return done.stdout


@pytest.mark.parametrize("name", [*FILES, "ci/code.sh"])
def test_a_change_of_code_changes_the_hash(repository, name):
    before = hash_of(repository)
    with (repository / name).open("a") as file:
        file.write("# more\n")
    assert (hash_of(repository) == before) == (name in DOCUMENTS)


def test_a_new_document_keeps_the_hash(repository):
    before = hash_of(repository)
    (repository / "docs/new.md").write_text("Text\n")
    (repository / "README.md").unlink()
    assert hash_of(repository) == before


@pytest.mark.parametrize(
    "change",
    [
        lambda root: (root / "firmware/new.c").write_text(""),
        lambda root: (root / "firmware/loop.c").unlink(),
        lambda root: (root / "firmware/loop.c").rename(root / "firmware/pass.c"),
        lambda root: (root / "firmware/loop.c").rename(root / "firmware/loop.md"),
        lambda root: (root / "firmware/loop.c").chmod(0o755),
    ],
    ids=["new", "deleted", "renamed", "code-as-document", "mode"],
)
def test_other_files_or_modes_change_the_hash(repository, change):
    before = hash_of(repository)
    change(repository)
    assert hash_of(repository) != before


def test_only_the_documents_are_deleted(repository):
    for _ in range(2):
        assert code(repository, "strip").returncode == 0
    left = {name for name in FILES if (repository / name).exists()}
    assert left == FILES.keys() - set(DOCUMENTS)


@pytest.mark.parametrize("name", ["docs/timing.md", "docs/verification/witnesses.md"])
def test_without_a_file_that_the_code_reads_there_is_no_hash(repository, name):
    git(repository, "rm", "--force", name)
    done = code(repository, "hash")
    assert (done.returncode != 0, done.stdout) == (True, "")


def test_the_jobs_get_no_hash_without_a_repository(tmp_path):
    (tmp_path / "ci").mkdir()
    shutil.copy(jobs.ROOT / "ci/code.sh", tmp_path / "ci")
    done = code(tmp_path, "hash")
    assert (done.returncode != 0, done.stdout) == (True, "")
