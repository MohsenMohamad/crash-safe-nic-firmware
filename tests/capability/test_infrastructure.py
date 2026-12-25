"""CAP-15 and CAP-16."""

import os
import re

ROLE = """\
- name: Write a file
  ansible.builtin.copy:
    dest: "{{ playbook_dir }}/written"
    content: "one\\n"
    mode: "0644"
"""
APPEND = """\
- name: Append a line
  ansible.builtin.shell: echo two >> "{{ playbook_dir }}/written"
"""
PLAYBOOK = """\
- name: Sample
  hosts: localhost
  connection: local
  gather_facts: false
  roles: [sample]
"""


def test_cap_15_ansible_second_run_changes_nothing(tool, tmp_path):
    tasks = tmp_path / "roles/sample/tasks/main.yml"
    tasks.parent.mkdir(parents=True)
    tasks.write_text(ROLE)
    (tmp_path / "play.yml").write_text(PLAYBOOK)
    env = {**os.environ, "HOME": str(tmp_path), "ANSIBLE_NOCOLOR": "1"}

    def changed() -> int:
        done = tool("ansible-playbook", "-i", "localhost,", "play.yml", env=env)
        assert done.returncode == 0, done.stdout
        recap = re.search(r"localhost\s+: ok=\d+\s+changed=(\d+)", done.stdout)
        assert recap, done.stdout
        return int(recap[1])

    assert [changed(), changed()] == [1, 0]
    tasks.write_text(APPEND)
    assert [changed(), changed()] == [1, 1]


def test_cap_16_sqlite_strict_table(tool):
    create = "CREATE TABLE run(id INTEGER PRIMARY KEY, duration INTEGER) STRICT;"
    valid = tool("sqlite3", "a.db", f"{create} INSERT INTO run VALUES(1, 20); SELECT * FROM run;")
    assert (valid.returncode, valid.stdout) == (0, "1|20\n")
    text = tool("sqlite3", "b.db", f"{create} INSERT INTO run VALUES(1, 'long');")
    assert text.returncode != 0
    assert "cannot store TEXT value in INTEGER column run.duration" in text.stdout
