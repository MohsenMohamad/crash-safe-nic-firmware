"""The lint job: format, Python, shell, workflows, document links, version
table, register header."""

import re
import subprocess
import tomllib
from collections.abc import Callable, Iterator, Mapping, Sequence
from pathlib import Path

import yaml

from nict import tables
from nict.results import InfrastructureError, Result, State

LINK = re.compile(r"\[[^\]]*\]\(([^)\s]+)\)")
HEADING = re.compile(r"^#+\s+(.*)$")
# The only condition of a job, for those that ci/jobs.txt marks as `code` (AUT-50).
SHORT_RUN = "github.event_name != 'pull_request' || needs.image.outputs.passed != 'true'"
CODE_FENCE = re.compile(r"^(```|~~~).*?^\1\s*$", re.MULTILINE | re.DOTALL)


def tracked_files(*patterns: str) -> list[str]:
    command = ["git", "-c", "safe.directory=*", "ls-files", "-z", "--cached", "--others"]
    listing = subprocess.run(
        [*command, "--exclude-standard", "--", *patterns],
        capture_output=True,
        text=True,
        check=True,
    )
    return sorted(name for name in listing.stdout.split("\0") if name and Path(name).exists())


def run_lint(_: Sequence[str]) -> list[Result]:
    sources = tracked_files("*.c", "*.h", "*.cpp", "*.hpp")
    scripts = tracked_files("*.sh")
    python = ["ci", "tools", "tests"]
    results = [
        _tool("clang-format", ["clang-format-21", "--dry-run", "--Werror", *sources], sources),
        _tool("ruff check", ["ruff", "check", "--no-cache", *python], python),
        _tool("ruff format", ["ruff", "format", "--no-cache", "--check", *python], python),
        _tool("mypy", ["mypy", "--cache-dir=/tmp/mypy", *python], python),
        _tool("shellcheck", ["shellcheck", *scripts], scripts),
        _tool("zizmor", ["zizmor", "--offline", "--no-progress", ".github"], [".github"]),
        _tool("actions lockfile", ["gh-actions-lock", "--verify-local"], [".github"]),
    ]
    checks: dict[str, Callable[[], Iterator[str]]] = {
        "document links": lambda: broken_links(Path(), tracked_files("*.md")),
        "version table": lambda: version_differences(
            Path("docs/toolchain.md").read_text(encoding="utf-8"),
            Path("tools/versions.toml").read_text(encoding="utf-8"),
        ),
        "register header": lambda: header_differences(
            Path("interface/registers.h").read_text(encoding="utf-8"),
            Path("docs/spec/device-interface.md").read_text(encoding="utf-8"),
        ),
        "settings header": lambda: settings_differences(
            Path("interface/settings.h").read_text(encoding="utf-8"),
            Path("docs/spec/device-interface.md").read_text(encoding="utf-8"),
        ),
        "workflow jobs": lambda: workflow_problems(
            Path(".github/workflows/ci.yml").read_text(encoding="utf-8"),
            tables.listed_jobs(),
            tables.code_jobs(),
        ),
    }
    for name, problems_of in checks.items():
        problems = list(problems_of())
        for problem in problems:
            print(f"{name}: {problem}")
        state = State.FAIL if problems else State.PASS
        results.append(Result(test=name, state=state, reason=f"{len(problems)} problems"))
    return results


def _tool(name: str, command: Sequence[str], inputs: Sequence[str]) -> Result:
    if not inputs:
        return Result(test=name, state=State.ERROR, reason="no files to check")
    code = subprocess.run(command, check=False).returncode
    state = State.PASS if code == 0 else State.FAIL
    return Result(test=name, state=state, reason=f"exit code {code}")


def anchors(text: str) -> set[str]:
    """The anchors that GitHub gives to the headings of a document."""
    found: set[str] = set()
    for line in CODE_FENCE.sub("", text).splitlines():
        if match := HEADING.match(line):
            title = re.sub(r"\[([^\]]*)\]\([^)]*\)", r"\1", match[1]).strip().lower()
            slug = re.sub(r"[^\w\- ]", "", title).replace(" ", "-")
            unique, number = slug, 0
            while unique in found:
                number += 1
                unique = f"{slug}-{number}"
            found.add(unique)
    return found


def broken_links(root: Path, documents: Sequence[str]) -> Iterator[str]:
    """Checks links inside the repository. The job has no network for the others."""
    for name in documents:
        document = root / name
        text = document.read_text(encoding="utf-8")
        for target in LINK.findall(CODE_FENCE.sub("", text)):
            if re.match(r"[a-z]+:", target):
                continue
            path, _, anchor = target.partition("#")
            linked = document.parent / path if path else document
            if not linked.exists():
                yield f"{name}: {target}: no such file"
            elif anchor and anchor not in anchors(linked.read_text(encoding="utf-8")):
                yield f"{name}: {target}: no such heading"


def version_differences(document: str, versions_toml: str) -> Iterator[str]:
    """Compares the table of docs/toolchain.md with tools/versions.toml."""
    listed: dict[str, str] = {}
    for names, versions, *_ in tables.markdown_rows(document, ("Tool", "Version", "Purpose")):
        tools = names.split(", ")
        # "6.8.0-163 from Ubuntu 24.04" names the version first.
        numbers = [version.split()[0] for version in versions.split(", ")]
        if len(numbers) == 1:
            numbers *= len(tools)
        if len(numbers) != len(tools):
            yield f"{names}: {len(tools)} tools, but {len(numbers)} versions"
            continue
        listed |= dict(zip(tools, numbers, strict=True))
    pins = tomllib.loads(versions_toml)
    pinned = {name: tool["version"] for name, tool in pins["tools"].items()}
    for name in sorted(listed.keys() | pinned.keys()):
        if listed.get(name) != pinned.get(name):
            yield f"{name}: table {listed.get(name)}, versions.toml {pinned.get(name)}"
    for name, package in pins["pypi"].items():
        if package["version"] != pinned.get(name):
            yield f"{name}: installed {package['version']}, listed {pinned.get(name)}"
    if f"`{pins['image']['snapshot']}`" not in document:
        yield f"the document does not name the snapshot {pins['image']['snapshot']}"


def specified_constants(specification: str) -> dict[str, int]:
    """The registers and events that the tables of the specification give a place."""
    constants: dict[str, int] = {}
    # Two registers that hold the two words of one value share a row.
    for offsets, name, *_ in tables.markdown_rows(
        specification, ("Offset", "Name", "Access", "Power-on", "Meaning")
    ):
        numbers = [int(offset, 0) for offset in re.findall(r"0x[0-9A-F]+", offsets)]
        names = [name] if len(numbers) == 1 else [f"{name}_LOW", f"{name}_HIGH"]
        constants |= {f"REG_{n}": number for n, number in zip(names, numbers, strict=True)}
    for offset, name, *_ in tables.markdown_rows(
        specification, ("Offset", "Name", "Access", "Meaning")
    ):
        constants[f"REG_{name}"] = int(offset.strip("`+"), 16)
    for offset, name, *_ in tables.markdown_rows(specification, ("Offset", "Name", "Meaning")):
        if register := re.match(r"(TBL_\w+) \(", name):
            constants[f"REG_{register[1]}"] = int(offset.strip("`"), 0)
    events = tables.markdown_rows(specification, ("Bit", "Event", "Level it refers to"))
    constants |= {f"EVENT_{name}": int(bit) for bit, name, *_ in events}
    constants["EVENT_COUNT"] = sum(name.startswith("EVENT_") for name in constants)
    for address, size, use, *_ in tables.markdown_rows(specification, ("Base", "Size", "Content")):
        start = int(address.strip("`"), 0)
        if use == "Registers":
            constants["REGISTER_BASE"] = start
        elif use == "Retained RAM":
            constants["RETAINED_BASE"] = start
            constants["RETAINED_SIZE"] = int(size.removesuffix(" KiB")) * 1024
    if queue := re.search(r"uses base `(0x[0-9A-F]+) \+ (0x[0-9A-F]+)·q`", specification):
        constants["REG_QUEUE_BASE"] = int(queue[1], 0)
        constants["REG_QUEUE_STRIDE"] = int(queue[2], 0)
    return constants


# How the rows of the settings bank window begin, and the constants of their offsets.
SETTINGS = {
    "RX_MODE": ("SET_RX_MODE",),
    "PAIRS": ("SET_PAIRS",),
    "MAC bytes": ("SET_MAC_LOW", "SET_MAC_HIGH"),
    "Unicast and multicast entry counts": ("SET_UNICAST_COUNT", "SET_MULTICAST_COUNT"),
    "RSS:": ("SET_RSS",),
    "RSS hash types": ("SET_HASH_TYPES",),
    "RSS key": ("SET_RSS_KEY",),
    "Coalescing": ("SET_COALESCING",),
    "RSS table": ("SET_RSS_TABLE",),
    "VLAN bitmap": ("SET_VLAN",),
    "Unicast entries": ("SET_UNICAST",),
    "Multicast entries": ("SET_MULTICAST",),
}


def specified_settings(specification: str) -> dict[str, int]:
    """The two windows, the rows of the settings bank window, and the places in an entry."""
    constants: dict[str, int] = {}
    for address, size, use in tables.markdown_rows(specification, ("Base", "Size", "Content")):
        if use == "Settings bank window":
            constants["SETTINGS_BASE"] = int(address.strip("`"), 0)
        elif use.startswith("Control command window"):
            constants["COMMAND_BASE"] = int(address.strip("`"), 0)
            constants["COMMAND_SIZE"] = int(size.removesuffix(" KiB")) * 1024
    for offsets, content in tables.markdown_rows(specification, ("Offset", "Content")):
        numbers = [int(number, 0) for number in re.findall(r"0x[0-9A-F]+", offsets)]
        names = next((n for text, n in SETTINGS.items() if content.startswith(text)), ())
        if not names:
            raise InfrastructureError(f"the settings bank window has an unknown row: {content}")
        # A range gives its last byte too.
        constants |= dict(zip(names, numbers, strict=False))
        if entry := re.search(r"at `0x[0-9A-F]+ \+ (\d+)q`: packets, microseconds", content):
            constants["SET_COALESCING_STRIDE"] = int(entry[1])
            constants |= {"SET_MAX_PACKETS": 0, "SET_MAX_USECS": 4}
        elif entry := re.search(r"(\d+) bytes each: bytes 0.3, bytes 4.5", content):
            constants["SET_FILTER_STRIDE"] = int(entry[1])
            constants |= {"SET_FILTER_LOW": 0, "SET_FILTER_HIGH": 4}
    return constants


def settings_differences(header: str, specification: str) -> Iterator[str]:
    """The header has every place of the two windows, and no other."""
    specified = specified_settings(specification)
    yield from _differences(header, specified)
    for name in specified:
        if not re.search(rf"\b{name}\b", header):
            yield f"{name}: missing in the header"


def header_differences(header: str, specification: str) -> Iterator[str]:
    """Every constant of the header is a place in the specification."""
    yield from _differences(header, specified_constants(specification))


def _differences(header: str, specified: Mapping[str, int]) -> Iterator[str]:
    code = re.sub(r"/\*.*?\*/|//[^\n]*", "", header, flags=re.DOTALL)
    enums = re.findall(r"enum : uint32_t \{(.*?)\};", code, re.DOTALL)
    given: dict[str, int] = {}
    for enumerator in (part.strip() for enum in enums for part in enum.split(",")):
        if not enumerator:
            continue
        match = re.fullmatch(r"(\w+) = (0x[0-9A-F]+|\d+)", enumerator)
        if not match:
            yield f"{enumerator}: not a name with a number"
        elif match[1] in given:
            yield f"{match[1]}: more than once"
        else:
            given[match[1]] = int(match[2], 0)
    if not given:
        yield "the header has no constants"
    # Nothing may hide outside of the enumerations that this check reads.
    rest = re.sub(
        r"enum : uint32_t \{.*?\};|#pragma once|#include <stdint.h>", "", code, flags=re.S
    )
    if rest.strip():
        yield f"not read by this check: {rest.split()[0]}"
    for name, value in given.items():
        if name not in specified:
            yield f"{name}: not in the tables of the specification"
        elif value != specified[name]:
            yield f"{name}: header {value:#x}, specification {specified[name]:#x}"


def workflow_problems(
    workflow: str, jobs: Sequence[str], code_jobs: Sequence[str] = ()
) -> Iterator[str]:
    """Every listed job runs through ci/run.sh, and `gate` waits for all of them. Only the
    condition of the short run can skip a job, and only one that needs no documents."""
    parsed = yaml.safe_load(workflow)
    defined = parsed["jobs"]
    for job in [*jobs, "gate"]:
        if job not in defined:
            yield f"{job}: not in the workflow"
            continue
        commands = [step.get("run", "").strip() for step in defined[job]["steps"]]
        if not {f"ci/run.sh {job}", 'ci/run.sh "$GITHUB_JOB"'} & set(commands):
            yield f"{job}: no step is exactly `ci/run.sh {job}`"
        steps = [defined[job], *defined[job]["steps"]]
        if any(step.get("continue-on-error") for step in steps):
            yield f"{job}: continue-on-error hides a failure"
        allowed = SHORT_RUN if job in code_jobs else None
        if job != "gate" and defined[job].get("if") not in (None, allowed):
            yield f"{job}: a condition can skip it"
    gate = defined.get("gate", {})
    if missing := set(jobs) - set(gate.get("needs", [])):
        yield f"gate: does not wait for {', '.join(sorted(missing))}"
    if gate.get("if") != "always()":
        yield "gate: must run always"
